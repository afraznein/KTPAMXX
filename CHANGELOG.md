# Changelog

All notable changes to KTP AMX will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Changed - core: a client command's admin flag is checked before the plugin sees it

`register_clcmd` and `register_concmd` take an admin flag, and core only passed it on: checking it was
left to each handler. Core now checks it too, as defence in depth. Handlers keep their own checks.

- The test is `cmd_access`'s: flag 0 and -1 are open to everyone, `ADMIN_ADMIN` takes any admin,
  otherwise one matching flag is enough. A level changed in `cmdaccess.ini` is the one tested.
- A refused command does not reach that plugin or the game. The player is told `You have no access to
  that command` in the console, in English, where a plugin may have used its own wording.
- Each refusal writes a `[CMDACCESS]` line to the AMXX log with the registered command, the plugin, the
  flag it needs and the player. A player gets 5 lines, then one every 10 seconds; the next line counts
  the ones left out. Arguments are never logged.
- Only that registration is skipped. If another plugin offers the same command to everyone, it runs.
- A plugin that registers bare `say` or `say_team` with a flag is listening to chat, so it is called as
  before. `say .foo` with a flag is a command and is checked.
- Not checked: the server console and rcon, commands a plugin issues with `amxclient_cmd`, and the
  Metamod path, which KTP does not run.

A plugin that registers a flag only so `amx_help` hides the command, and lets other players in from its
handler, must now register flag 0.

### Fixed - stats_logging 1.42.0: tracked rows keep their slots, and the latency line has a real ping

Goes out in the same build as 1.41.0 below.

- Keep low-priority log lines from displacing tracked rows. No wire format, schema or daemon change.
- `triggered "latency"` logged `(ping "0")` for every player since 2.6.14: `client_disconnected` reset the
  ping totals before the line read them. They are read first now. A player who leaves before the first
  sample (19.5 s) logs no latency line, where a 0 would be a made-up value.
- Removed the plugin's old log buffer and its 5-second task. Nothing had written to it since the headshot
  marker moved into `frag_context`.

### Fixed - stats_logging 1.41.0: own-weapon kills follow the gun itself, not the nearest one

`own_weapon_kill` worked out whose gun a player had picked up from position: the nearest gun of that
type dropped within 256 units in the last 300 s. Nothing told it when the game had removed a gun, so
an older drop of the same type lying nearer, or already gone, gave the picker the wrong owner. A real
own-weapon kill then logged nothing, and killing the older owner logged one that never happened.

The gun is now followed as an entity. In `dod.so` every drop, the drop key and death alike, goes
through `CWeaponBox::PackWeapon`, which keeps the `weapon_*` entity and points its owner at the box;
a pickup runs `CBasePlayerItem::AttachToPlayer` on that same entity. `stats_logging` stamps the first
owner on the entity index when it first sees the gun in a player's hands, and a kill compares the
stamp of the gun the killer is holding with the victim. Distance and age no longer matter.

- An entity index can be used again half a second after it is freed, so the stamp is cleared from
  ReAPI's `RH_ED_Free` hook, which runs before the index is available again. If the hook does not
  register, the stat turns itself off and says so in the log.
- A gun whose first holder was never seen (one lying in the map) has no owner and credits nobody.
- A hand-off during a stats pause, which DODX does not report, is now seen by the zone poll.
- `owner_drop` and `since_drop_s` keep their meaning. No wire field, schema ordinal or daemon change.

`stats_logging` now reads entities through ReAPI, so it needs the `reapi` module loaded, as
KTPMatchHandler already does; without it the plugin does not load. No module changes.

`scripts/test_own_weapon_ledger.py` compiles the ledger's Pawn as C++ and runs it against a fake of
the game's weapon entities, including the positions of a failed Lane B run.

### Removed - dodx: five diagnostic natives and four hook handlers that nothing used

- `dodx_test_dump_round_timers`, `dodx_test_scan_gamerules`, `dodx_test_dump_score_tick`,
  `dodx_debug_dump_ammo` and `dodx_debug_player_state` are gone from the module and `dodx.inc`. They were
  written to find the half clock, the scoring tick and the grenade slots; the natives that came out of
  that (`dodx_get_round_time`, `dodx_get_score_tick_time`, `dodx_get_grenade_ammo_index`) stay, and so do
  the `dodx_test_dispatch_*` drivers. The `[DODX] round-timer offsets` log line goes with them: the
  offsets it listed had no other reader.
- `DODX_OnRegUserMsg`, `DODX_OnClientConnected`, `DODX_OnSV_Spawn_f` and `DODX_OnSetClientKeyValue` were
  never registered with ReHLDS, so they never ran. `scripts/test_hook_handlers_registered.py` fails on a
  handler that nothing registers.

**A plugin compiled against one of the five natives will not load with this module.** No plugin in the
KTP repos imports one.

### Changed - dodx: rewind flag bit 7 reaches the shot row

The engine sets bit 7 (128) of the `ktp_rewind_v1` flags while `sv_unlag_percmd` is on.
`KTPShotGeom::stampRewind` masked the flags to seven bits, so `rw_flags` never showed it. The mask
is now eight bits. No native signature, wire field or plugin changes, and with the cvar at its
default of 0 the shot line is the same as before.

**Deploy order: the stats daemon first, this module second.** A KTPHLStatsX daemon that accepts
`rw_flags` only up to 127 stores the whole rewind group NULL for a shot that carries bit 7. Leave
`sv_unlag_percmd` at 0 until both are live.

## [2.7.33.6104] - 2026-12-23 - dodx

dodx md5 `884de6e43909c5d600d803f55434aadb`.

### Fixed - dodx: a new gun handed out during a stats pause is no longer reported as a pickup

`dod_client_weaponpickup` is a diff of `pev->weapons` taken in the PreThink hook, and the hook
returned before the diff while stats were paused. KTPMatchHandler pauses stats for every round
freeze, and a restart strips and respawns everyone inside it, so the first live usercmd compared
the new loadout with the last round's. A player whose gun had changed got a pickup of the new gun
and a drop of the old one, at spawn. A player back on the same gun got nothing.

`stats_logging` believed both. The pickup found no gun on the ground, so the player's own gun was
held as nobody's and a kill on them with it logged no `own_weapon_kill`. The drop put a gun on the
ground that did not exist, with the player as its first owner, so a teammate handed that type at the
same spawn could inherit the stamp and the player could later be logged as killed with a gun their
class never carried.

The baseline now follows every usercmd and only the report waits for stats (`KTPWeaponDiff.h`), the
same rule `KTPApplyCurWeapon` uses. Pickups and drops in live play are unchanged, including in the
first usercmds after round-live. No forward signature, native, wire field or plugin moves.

Two limits. The pause runs on for about 4 s after the respawn, until RoundState 1, and a real
pickup or drop in that window is now not reported at all; before, it was reported late, at
round-live. And a restart while stats are not paused (warmup, or no match running) still reports
the false pair: `SpawnThink` strips and re-equips inside one think, so the diff never sees an empty
set.

`scripts/test_weapon_diff.cpp` drives a restart onto a different gun, and its negative control
restores the early return. `scripts/test_weapon_baseline_in_pause.py` checks that both PreThink
paths follow the weapons before the paused branch returns.

## [2.7.33.6100] - 2026-12-22 - dodx

dodx md5 `f5d91b86764508378bab516e2cb4e020`.

### Fixed - dodx: DeathMsg's renamed-weapon ids are translated, so a bayonet kill is not a brit_knife

The DeathMsg byte is the weapon's own id, and its weaponData index, only below 32.
`CDoDTeamPlay::DeathNotice` (fleet `dod_i386.so` md5 `4f4727b2…`) renames some kills before it
logs them and writes those with ids of its own, in a different order from `weaponData`:
mortar 32, scoped_fg42 35, fcarbine 36, bayonet 37, scoped_enfield 38, mills_bomb 39,
brit_knife 40, both butts 42, enf_bayonet 43. The byte-id fix above took every byte under 42
as a `weaponData` index, so each of those resolved to a neighbour: bayonet to `brit_knife`,
scoped_enfield to `garandbutt`, mills_bomb to `enf_bayonet`, brit_knife to `mortar`,
fcarbine to `mills_bomb`, scoped_fg42 to `scoped_enfield`, mortar to `scoped_fg42`. The
butts (42) and enf_bayonet (43) fell outside the table and kept the held read. Lane B run
`49989218375` caught the bayonet one: an Axis kar bayonet kill logged `bayonet` by the engine
and `brit_knife` on the frag-context marker, so the daemon could not join them.

`KTPKillHold::deathMsgWeapon` now maps 32 and up back to the weaponData index by name. The
two butts share 42, so the killer's CurWeapon picks: a k43 (or k43butt) is `k43butt`,
anything else `garandbutt`. 33, 34, 41 and anything past 43 are never sent and stay 0.

What moves for a consumer: `client_death`, `weaponstats` kill counts and the frag-context
weapon now carry the engine's name for those nine variants on both the held-kill and the
DeathMsg-first paths. Only British, para, scoped, bayonet, butt and mortar kills change. No
wire field, schema ordinal, native, forward signature or migration moves.

`scripts/test_kill_hold.cpp` feeds the real bytes for every variant and adds the Lane B
bayonet pair. A third negative control, `-DNEGATIVE_CONTROL_IDENTITY_DECODE`, restores the
byte-as-index decode and fails on it; ci.yml runs it. The harness's garbage fill is now an odd
byte, because GCC 13 at `-O1` and up read the old `0x5a` bool as false in one inlined test and
true in another, failing a check on `main` that GCC 9 in CI passes.

## [2.7.33.6092] - 2026-12-15 - core, dodx, stats_logging 1.40.0

core md5 `4972c8680a6d41b3f965c2da08256208`, dodx `d2b5c5ed4306010be44033184e71c136`,
stats_logging `0506878ea3b42fdb533ab2ebca9a9744`.

### Fixed - core: tasks no longer run in the frame after a console `quit`

`quit` runs `Host_ShutdownServer` from `Cbuf_Execute`, which frees every entity's private data,
and the same host frame then still calls `SV_Frame`. `SV_Frame_RH` ran plugin tasks, frame
callbacks and pending putinserver forwards there, so a task due in that frame read freed game
data. Chicago 27017 crashed this way at the 2026-12-10 nightly: `quit` landed a few hundred ms
after a map change, a 0.1 s `KTPAdminAudit` task logged after `Server shutdown`, and the next
plugin call into `dodx_area_get_data` dereferenced a NULL capture-area pdata. `SV_Frame_RH` now
returns after the engine's own frame when the server is no longer active. Metamod never reaches
`StartFrame` on an inactive server, so this is parity, not a new behaviour. Unrelated to the
#202 clear-order change: a console `quit` never reaches `SV_InactivateClients`.

### Fixed - dodx: CP and capture-area natives return 0 when the entity's private data is gone

`dodx_area_get_data` and `dodx_area_set_data` read `pvPrivateData` with no check, and the CP
natives checked only for a NULL edict. Nothing clears the CP cache on a console `quit`, and on a
console `map` `plugin_end` runs after `Host_ShutdownServer` freed every entity's pdata, so
`stats_logging`'s `plugin_end` closing an open objective attempt reads `CA_timetocap` from a freed
area. Every pdata read in `NCP.cpp` and `CObjective::UpdateOwner` now goes through
`PDATA_USABLE` (edict set, not free, pdata set); the area natives return 0 for every key, including
`CA_edict`, which is the plugin's test for it, and log one line per process instead of raising a
native error. `scripts/test_shutdown_pdata_guard.py` holds both fixes, with a `--selftest` of
seven mutations.

### Added - stats_logging 1.40.0: per-shot `frame_gap` from the engine's `ktp_rewind_frame_v1`

The shot line appends `(frame_gap "%d")`: `realtime - oldrealtime` of the server frame that ran
the shot's packet, in microseconds, 0-999999, `-1` when there is no rewind record or the engine
lacks the API. It is the late-frame vs clean-frame split for hit share. dodx resolves the new
named engine API next to `ktp_rewind_v1` and stamps the gap into the rewind stash in the same
PreThink read. New native `dodx_get_shot_rewind2(id, rw[4])` is `dodx_get_shot_rewind` plus
`[3]` the gap; `dodx_get_shot_rewind` is unchanged for plugins built against it. Header mirrored
byte-for-byte; adding it to header-drift's loop needs a
workflow-scoped push and is left to a follow-up. The daemon reads the property by name
and stores NULL when it is absent, so `KSC_SCHEMA_CONTRACT` stays 26. **Ordering:** the new plugin
needs a dodx with `dodx_get_shot_rewind2`, or it fails to load; ship the module no later than the
plugin. The worst-case shot line is now 946 B against the 960 B ring.

## [2.7.33.6087] - 2026-12-09 - core, dodx

core md5 `90e270b77bf276ca8b5256671709a9a9`, dodx `8404e7d5630094c5f26a6c1f41c2d822`.

### Added - tools: `tools/amxx-inspect/`, read-only dumpers for compiled `.amxx` plugins

Three standard-library scripts that list a plugin's natives, its version- and sha-shaped strings, and the natives and publics two builds do not share. They lived only on one workstation; nothing in the build or the shipped plugins uses them.

### Changed - ktp_discord.inc 1.3.7: the relay's certificate is verified

Both senders, `ktp_discord_prewarm` and `ktp_discord_curl_post`, set
`CURLOPT_SSL_VERIFYPEER 0`, so every plugin that includes this file sent `X-Relay-Auth`
over TLS that accepted any certificate. KTPMatchHandler fixed its own copy in its #78. They
now set `VERIFYPEER 1` and `VERIFYHOST 2` through `ktp_discord_curl_tls`. **Ordering:** this
needs amxxcurl 1.4.0-ktp or later on the instance. The older module has no usable CA bundle,
so every Discord request from a plugin rebuilt against this include fails there with curl
code 77. Ship rebuilt consumers only where the module is 1.4.0+.

### Fixed - ktp_discord.inc 1.3.7: a perform that did not start leaked its handle

`curl_easy_perform` reports a transfer that did not start (amxxcurl 1.3.19+), and then the
completion callback never fires. Both senders ignored the return, so the handle leaked and
the prewarm's once-per-process latch stayed set with no request made. `ktp_discord_curl_start`
now logs the return, frees the handle and re-opens the latch. Older modules always return 0,
so this is inert on them.

### Fixed - core: a map change from inside a `RequestFrame` callback no longer walks an emptied queue

`ExecuteFrameCallbacks` fixes its count up front and then pops the queue. A callback that ran
`server_cmd("map ...")` plus `server_exec()` reached `g_frameActionMngr.clear()` from the map-change
teardown before it returned, so the loop carried on: it ran actions the next map's `plugin_init`
had just queued in the old frame, then called `front()` on an empty deque, which only asserts, and
executed and freed an action that `clear()` had already destroyed. `clear()` now bumps a
generation the loop checks, and the loop also stops on an empty queue. Actions queued during the
callback run on the next frame, as any action requested inside a frame already does. No fleet
plugin calls `RequestFrame` today. Held by `scripts/test_frame_action_clear.cpp` (compiles the real
`CFrameAction.h`; CI runs it shipped, as a negative control and against the pre-fix loop) and a new
case in `scripts/test_reentry_guards.py`.

### Documented - core: `plugin_end` on the `map` path runs after the engine shut the server down

`Host_Map` calls `Host_ShutdownServer` before `SV_InactivateClients`, so on a console `map` (which
KTPMatchHandler's changelevel watchdogs use) `plugin_end` runs after clients were dropped, entities
freed and the log file closed; lines logged there reach UDP log addresses but not the file. The
comment in `SV_InactivateClients_RH` claimed game state was still valid there; it now says that holds
only for changelevel and restart. Behaviour is unchanged; running the hook before the shutdown would
be a KTP-ReHLDS change.

### Fixed - dodx: the grenade attribution pool is cleared on every map activate

`g_grenades` was cleared only in `DODX_OnChangelevel`, which hangs on `PF_changelevel_I` and so
runs only for the game DLL's own `pfnChangeLevel`. A console `changelevel` (an admin changemap, an
rcon changelevel), a `map` or a `restart` skipped it. An entry from a grenade that exploded in the
last two seconds of the old map then survived with its old-map expiry, about 25 minutes into the
new map's clock, and `Grenades::find` prefers the latest expiry, so it outranked every fresh entry
on the same edict: damage and kills from that edict were booked to the stale entry's player and
weapon. `DODX_OnSV_ActivateServer` now clears the pool beside the grenade entity tracker, which
covers every map-change path; Metamod's `ServerDeactivate` clears it too. The rest of what
`DODX_OnChangelevel` resets was already repeated or re-armed on activate.
`scripts/test_dodx_map_reset_parity.py` holds that: every reset in `DODX_OnChangelevel` must be
made by the activate hook or a static helper it calls, with a `--selftest` of nine mutations.

### Fixed - core: tasks the next map registers during a task-driven map change survive (#203)

A task callback that runs `server_cmd("map ...")` plus `server_exec()` (KTPMatchHandler's two
changelevel watchdogs do) changes map before it returns. The map-change clear inside it was
deferred, the next map's `plugin_precache` and `plugin_init` registered their tasks into the
slots it freed, and `startFrame` then ran `m_Tasks.clear()` on the outermost frame, destroying
them and leaving `m_ActiveCount` counting tasks that no longer existed. The deferred vector clear
is gone: each task is already freed one by one, so the outermost frame only ends the deferral.
Held by `scripts/test_task_deferred_clear.cpp`, which compiles the real `CTask.cpp` (CI runs it
shipped, as a negative control and against the pre-fix `startFrame`), and by
`scripts/test_reentry_guards.py`.

### Fixed - core: per-map plugin state is cleared before the next `plugin_precache` (#202)

From the second map on, `KTPAMX_ReloadPlugins` cleared tasks, frame actions, menus, the handle
tables (Array, Trie, DataPack, text parser, game config), HUD sync objects, dynamic admins, cvar
hooks and xvars at `SV_ActivateServer`, after the new map's `plugin_precache` had run, so anything
a plugin made in `plugin_precache` was gone by `plugin_init`. Those clears, and
`modules_callPluginsUnloading` (ReAPI drops plugin hookchains there), moved to a new
`KTPAMX_ClearPluginMapState`, which `SV_InactivateClients_RH` runs after `plugin_end` and after
`callNext`, so fakeclient drops still see live plugin state. The first map is unchanged, and a
failed changelevel clears nothing because the engine refuses before the hook. Anything registered
after that point (precache, activate-time module forwards such as dodx's `controlpoints_init`,
`plugin_init`) now survives into the map. Held by `scripts/test_map_state_clear_order.py`.

### Changed - build: `build_linux.sh` reports the AMBuild it builds with against CI's pin

CI pins AMBuild by commit (`AMBUILD_SHA` in `ci.yml`), but `build_linux.sh`, which makes the
binaries that ship, accepted any importable `ambuild2` in `~/.ambuild-venv`. It now prints the
installed AMBuild version and commit (from pip's `direct_url.json`) and warns when it is not the
pinned one, or when it cannot tell. It only warns; the build goes on. The install hint reads the
pin from `ci.yml` instead of carrying a second copy. `support/check_ambuild_pin.py`, tested by
`scripts/test_check_ambuild_pin.py` in CI.

### Added - dodx: `dodx_clear_user_cheat_flags(id)` clears console god and notarget

The engine's `god` and `notarget` commands toggle `FL_GODMODE` / `FL_NOTARGET` and check
`sv_cheats` only when toggled, so a flag set during practice mode survived the end of practice: a
player in god mode cannot die, so nothing respawns him out of it until a round restart, team change
or map change. Extension mode has no fun or engine module, so no plugin could clear them. The new
native clears both on one player. **Field this dodx on all 24 servers before any plugin calls it:**
AMXX resolves natives when a plugin loads, so a plugin built against it fails to load outright on an
instance whose dodx lacks it. KTPPracticeMode's exit loop is the intended caller, as a follow-up
after this module wave. Held by `scripts/test_clear_cheat_flags_native.py` (`--selftest`, nine
mutations).

### Fixed - dodx: `dod_damage_pre` fires while stats are paused

`Client_Health_End` returned on `!isModuleActive()` before the forward, so every stats pause
(KTPMatchHandler's wait for the first live round, each round freeze during a live match, and the
stretch after a `.testmatch` until the next match or map) also switched off KTPGrenadeDamage's
reduction, and grenades did full damage. The handler now resolves attacker, weapon and team attack
and fires `dod_damage_pre`, with its heal-back, either way, then returns before `saveHit`, the
melee `saveShot`, `client_damage` and the kill path when paused, so what stats record is unchanged.
While paused it now also zeroes `v.dmg_take` on the Health message, as it always has while stats
run. KTPGrenadeDamage is the only fleet plugin with a `dod_damage_pre` handler. Held by
`scripts/test_damage_pre_ahead_of_pause.py` (`--selftest`, six mutations).

## [2.7.33.6062] - 2026-12-02 - core, dodx, stats_logging 1.39.2

core md5 `6a1df194657a863f2f9e95d4996c417a`, dodx `cbdf27dbdc452051fe945fa92d29420a`,
stats_logging `6119107accc18223aa1c61062099d6b4` (live 2026-12-03).

### Fixed - dodx: an invalid-map changelevel no longer tears down the map being played

`DODX_OnChangelevel` cleared the CP list, the edict base and grenade tracking on every game-DLL
`pfnChangeLevel`, even one naming a map the engine then rejects. Play continued, the PreThink
recovery re-`Init`ed every slot (`ingame = false`), and DODX counted nothing for the rest of the
map. It now tears down only when `pfnIsMapValid` accepts the target, the same test core latches
`g_bMapChangeInProgress` on. An admin `changelevel` never reached this hook and is unchanged.

### Fixed - dodx: two flags taken inside the score deferral each keep their own CP

A capture's `ObjScore` arrives before its `SetObj`, so the score was marked pending and resolved
about 0.25 s later from `g_lastCapturedCP`, the most recent flip. A second flag flipping inside
that window took the first flag's cappers too, so `dod_score_event` (and KTPScoreTracker's CP
name) reported the second flag for both. `Client_SetObj` now hands each pending score the CP that
flipped right after it; the send-time read of the last flip stays as the fallback when no flip
followed.

### Fixed - dodx: the stats-pause flag is cleared on every map activate

`g_bStatsPaused` was cleared only by KTPMatchHandler's `plugin_init`. `DODX_OnSV_ActivateServer`
now clears it too, before `callNext`, so it runs ahead of any plugin's `plugin_init`; the
plugin's own reset stays. A pause carried over from the last map no longer keeps every stat
off when that plugin is missing or fails early.

### Fixed - dodx and stats_logging 1.39.2: post-match lines no longer carry the finished match's id

`dodx_get_match_id` returned 0 without touching the caller's buffer when no id was set, and
`stats_logging` keeps the id in a global. After KTPMatchHandler cleared the id, every
`weaponstats`, `weaponstats2`, `time` and `latency` line kept the finished match's
`(matchid "...")` until the next match, across map changes. The native now writes an empty string
in that case, and `stats_logging` 1.39.2 clears its buffer before each call, so either half alone
fixes it. HLStatsX takes match context from its own server state for these lines, so stored stats
were not misattributed; raw-log readers were. No new native and no `KSC_SCHEMA_CONTRACT` change, so
the plugin and dodx can ship in either order.

### Fixed - core: a pending `client_putinserver` is dropped with the client

A client dropped between `spawn` and being fully spawned left its bit in `g_putinserver_mask`, so
the slot's next occupant could get a `client_putinserver` for the old session if it became spawned
without passing `SV_Spawn_f` (a fakeclient). `SV_DropClient_PostHook` now clears the slot's bit.

### Documented - `inconsistent_file`'s `reason` is empty in extension mode

The ReHLDS `SV_CheckConsistencyResponse` hook carries no reason: the engine builds its drop
message only after asking whether the file is inconsistent. So `reason` is always empty and a
plugin's edit to it is discarded. `amxmodx.inc` now says so; behaviour is unchanged.

### Changed - build: a shallow clone is refused instead of stamping build number 1

`support/generate_headers.py` took `git rev-list --count HEAD` as the fourth version field, and a
`--depth=1` clone answers 1, so CI artifacts read `2.7.33.1`. It now refuses a shallow clone.
`KTPAMXX_ALLOW_SHALLOW=1` builds anyway and stamps the build number `shallow`
(`2.7.33.shallow`), with 0 in the numeric slots that cannot carry text. `ci.yml` checks out with
`fetch-depth: 0`. Same fix KTP-ReHLDS made in its #62.

`AMXX_VERSION_NUM` is frozen at 303. The upstream formula (`major*100 + minor*10 + release`)
assumes single-digit fields and would have gone backwards to 280 at 2.8.0; plugins compare it only
against upstream-era values.

### Changed - build: `build_linux.sh` checks the `public/amtl` submodule up front

A non-recursive clone used to fail deep in the compile on `amtl/am-string.h`. The script now stops
first and prints `git submodule update --init`. Its missing-AMBuild hint pointed at
`checkout-deps.sh`, which clones upstream AMX Mod X; it now prints a `pip install` of the AMBuild
commit CI pins. The `stats_logging.amxx` staging block is gone: the script runs `--no-plugins`, so
it could only ever print SKIPPED.

### Added - CI: pinned dependencies, the shipped plugins compiled, two more source gates

- `ci.yml` pins KTPHLSDK and AMBuild by SHA (`KTPHLSDK_SHA`, `AMBUILD_SHA`), so a push to either
  can no longer change what CI builds. Move them deliberately.
- `ci.yml` compiles `plugins/dod/stats_logging.sma` and `plugins/admin.sma` with the amxxpc this
  build just produced and no test defines (`scripts/ci_compile_shipped_plugins.sh`), and fails on a
  compile error, a missing `Done.` or an empty output. Nothing in CI compiled the production
  branches before.
- `scripts/test_precache_gate.py` holds the `ss_loading` precache gate in source: the
  once-per-map work in `PF_precache_model_I_RH` must sit behind a top-level
  `GetState() == ss_loading` test. Its `--selftest` reintroduces the pre-gate shape and its
  near variants and requires each to fail.
- `header-drift.yml` prefix-checks `IGameClient`, `IRehldsServerStatic` and `IRehldsServerData`
  in `rehlds_interfaces.h` against KTP-ReHLDS (`scripts/check_vtable_prefix.py`, with a
  `--selftest`). The engine's own checker reads only `rehlds_api.h`, and the precache gate calls
  `IRehldsServerData::GetState()` by slot.

### Documented - `amxx.cfg` runs once per process in extension mode

Kept as decided: README now lists it under the extension-mode limitations.

## [2.7.33.6049] - 2026-11-23, and the builds before it

core md5 `8de806093024d7faa76fed1e28d84662`. The entries below went live in this build or an earlier
2.7.33 one; they were not split by build when they shipped.

### Fixed - core: plugin_precache no longer runs during changelevel teardown

In extension mode, `PF_precache_model_I_RH` runs `plugin_precache` and registers every queued
`force_unmodified` file on the first `precache_model` after `SV_InactivateClients_RH` re-arms it.
It took that first call to mean the next map had started loading. It does not have to: on
2026-11-22 a server took a `precache_model` while it was still dropping clients for an admin
changelevel, ran `plugin_precache` before any map had started loading, and the engine stopped the
server with `Host_Error: PF_ForceUnmodified: '...' Precache can only be done in spawn functions`.

The hook now does that work only while `IRehldsServerData::GetState()` reports `ss_loading`,
which is the condition `PF_ForceUnmodified` itself enforces. Any other call passes straight
through and leaves the hook armed for the real load. With no ReHLDS server data it behaves as
before.

`public/resdk/engine/rehlds_interfaces.h` (vendored ReSDK) gains the `IRehldsServerData` slots
from `GetOldTime` through `GetSignonBuf`, copied in order from KTP-ReHLDS so the class now matches
the engine's slot for slot. No API version change: the engine has implemented them at 3.16 all
along. The header-drift gate covers `rehlds_api.h` only, not this class.

Ships in a core wave (`ktpamx_i386.so`); no plugin or dodx dependency.

### Fixed - 1.39.1: untracked play is logged again after a server's first match

`g_kscAllowUntrackedEvents` starts true, is cleared whenever a producer context closes or activates,
and was set again only by the next match start. So once a server had hosted one match, every
untracked `damage`, `frag_context`, `assist` and `cap_break` line stopped, along with the map-load
`KTP_FLAG_POSITION` rows, until the nightly restart.

It now reopens when `ktp_match_end` reports a clean end: the forward names the map currently being
played and no producer context is held once this match's has closed. That covers a regulation end,
a decisive OT, the OT round limit and the completed-second-half finalize on reload.

It stays closed on:

- `ktp_half_end`. The first half's end is a match still in progress.
- An abandoned match. KTPMatchHandler's `finalize_abandoned_match` fires `ktp_match_end` from the
  next map and passes the abandoned map's name, so the map check fails.
- `.forcereset` and `.cancel`. Neither fires the forward; the context closes on the DODX id mismatch
  as before.
- A `ktp_match_end` for some other match while a newer candidate or stream is held.

Tracked lines, sequences and health are unchanged. No `KSC_SCHEMA_CONTRACT` bump: untracked lines
keep the `(matchid "-") (half "0") (sequence "0")` form the daemon already accepts before a first
match. Ships in a plugin wave with no module dependency.

### Fixed - dodx: CurWeapon is applied while stats are paused, so a freeze respawn gets its own gun

`Client_CurWeapon` dropped the whole message while `isModuleActive()` was false, and the round
freeze pauses stats. A player who respawned into a new class during the freeze kept `current`
on the previous life's weapon until the next CurWeapon, so hits, damage, `weaponstats` hit
counts, the `damage` line and frag-context `k_clip` went to a gun they no longer held. Three
Lane B 11-12 kills show it (held `bar` against logged `garand` and `thompson`, held `mp40`
against `mp44`). The DeathMsg byte fix above corrects the kill's weapon; this corrects
everything else read from `current`.

The in-hand weapon, `old` and the tracked clip now follow every CurWeapon. Only `saveShot`
still waits for stats to be live, so nothing fired during a pause is counted. Tracking the
clip through the pause also means the first live shot is compared against the clip the player
actually holds; before, it was compared against the pre-pause clip and was missed whenever that had changed. That
is the only shot-count change, at most one shot per weapon per pause, and it is a shot that
was really fired.

`dod_client_weaponswitch` now also fires for a switch made during a pause, which is when it
first becomes true. KTPMatchHandler's AC weapon timeline is its one consumer and wants exactly
that.

The update lives in `KTPCurWeapon.h`; `scripts/test_cur_weapon.cpp` drives it, and its
negative control (the old drop-while-paused handler) fails 11 checks including all three Lane
B pairs.

### Fixed - dodx: DeathMsg's weapon is a byte id, so the engine-weapon fixes finally take effect

`Client_DeathMsg` read the message's third parameter as a logname string. DoD sends it as a
BYTE weapon id, and the core hands a byte to a module handler as a pointer to an int, so the
handler compared the bytes of that int against every `logname`, matched none, and always
resolved weapon 0. Both earlier fixes depended on that resolution and so did nothing in
production: the kill hold above released every held kill under the hook's held weapon
(`resolve()` keeps the held read when the engine weapon is 0), and the 2.7.33.6004 record was
never written.

Measured on eight Lane B runs (11-09 to 11-15): none of the seven kills whose hook read
disagreed with the engine's weapon was reported under the engine's weapon, before the hold or
after it. Run
`43166041981`, on a build carrying the hold, leaked three (held `bar` against logged `garand`
and `thompson`, held `mp40` against `mp44`), each a bot's first kill after a round-freeze
respawn into a new class. The `mortar` frag-context markers the nightlies show on most runs
are the same defect on the other ordering: when `DeathMsg` reports first it fired
`client_death` with weapon 0, which is `mortar`.

The weapon is now the byte itself, accepted when it is a stock `weaponData` index (DoD's
DeathMsg ids are those indices, `garandbutt` and `k43butt` included) and 0 otherwise.

What moves for a consumer:

- **A held kill is reported under the engine's weapon**, as the kill-hold entry above
  already described; `weaponstats` kill counts move from the held weapon to the logged one.
- **A kill `DeathMsg` reports first carries its real weapon instead of `mortar`**, so its
  frag-context marker joins on the weapon instead of falling to the daemon's `mortar` escape.
  The same applies to suicides and world deaths whose `DeathMsg` names a weapon.
- **The late-`Health` record is now written**, so that path's second report carries the
  engine's weapon. How many reports fire is unchanged.
- No wire field, schema ordinal, native, forward signature or migration moves.

`scripts/test_kill_hold.cpp` now feeds `DeathMsg` the pointer-to-int the core delivers and
decodes it with the handler's own call. A second negative control,
`-DNEGATIVE_CONTROL_STRING_DECODE`, restores the string read and fails on every Lane B pair,
the ones the kill-hold entry was written against included.

### Changed - 1.39.0: the move census emits untracked play, under the explicit sentinel

Ruled 2026-11-02 (keep untracked play separate, and make it reachable). `ksc_move_flush_window`
reset and discarded every window that belonged to no tracked half -- warm-up, pubs, the gap between
halves -- so the census never measured the population that holds most of the duck-actuation volume.
It now emits those windows with `(matchid "-") (half "0") (sequence "0")`, the same sentinel the
damage, frag-context, cap-break and assist streams already use.

- An untracked line takes no per-type sequence and goes through `ksc_untracked_buffer()`: it is not
  charged to any half's health counters and is never retained for resend, so tracked continuity and
  health are unchanged.
- The boundary splits are the ones 1.27.1 added. Activation closes the warm-up window as untracked
  BEFORE the manifest; a half's close emits its last partial window as tracked BEFORE the context is
  cleared. Neither population is labelled as the other.
- The sentinel is written from the trackedness flag inside the function, not taken from the caller's
  arguments.
- Tracked lines are unchanged: same fields, same order, same sequence space.

**Deploy order is load-bearing: the KTPHLStatsX daemon that admits the sentinel ships FIRST.** An
older daemon refuses every untracked `move_census` line at dispatch, silently, and the census then
reads as if this producer never shipped. No `KSC_SCHEMA_CONTRACT` bump and no new capability: the
line's shape is unchanged.

Volume: at most one line per connected, moving player per 30 s window on a server with no tracked
half, on the shared 128-entry ring that drains every 5 s.

### Fixed - dodx: a kill the Damage hook sees first is reported under the weapon the engine logged

The frag-context marker, the headshot flag and DODX's own per-weapon kill counter all take
their weapon from the `client_death` forward, and HLStatsX joins the marker to the stock kill
line on that name. When the Damage hook reported a death it used the attacker's held weapon,
which can be one the engine never logged: a bot respawned into a new class before any
`CurWeapon` for the new gun, a weapon switch, a butt or bayonet hit. The daemon's
`AND weapon IN (...)` then matches no row and the kill reads as frag loss.

The 2.7.33.6004 fix reached only the late-`Health` ordering, where `DeathMsg` reports first
and leaves a record. The ordering the Lane B nightly keeps hitting is the other one: `Health`
arrives first and suppresses `DeathMsg`, so the held weapon went out. Run `42970288647`
carried two such kills (held `mp44` against logged `kar`, on a headshot; held `scopedkar`
against logged `kar`), and between them they account for every content failure in that run:
`headshot` 11 vs 10, `frag_context_diagnostics`, `frag_context_claimed`,
`frag_producer_clocks`, `capture_health`, `capture_context_isolation`, and the
`v5_match_report` frag-counter reconcile (*daemon rejected 2*).

The Damage hook now holds its report (attacker, held weapon, hitplace, teamkill flag) until
`DeathMsg` for the same victim names the engine's weapon, and reports then. The hook's
attacker, hitplace and teamkill detection are kept; only the weapon comes from `DeathMsg`,
and only when `DeathMsg` names the same killer and a weapon `weaponData` knows. A held kill
whose `DeathMsg` has not arrived within the existing 33 ms dedup window is reported with the
held weapon from the victim's next `PreThink`, so a kill is never lost; a disconnect or
`dodx_reset_all_stats` reports any held kill first, and one stamped after the current time
(a map change) is dropped rather than credited into the new map.

What moves for a consumer:

- **One `client_death` per death, as before.** The dedup window and the observed-deaths
  tally are unchanged; the forward fires from the `DeathMsg` handler instead of the `Health`
  handler, normally within the same server frame.
- **The weapon changes only where the two names disagreed.** `weaponstats` kill counts move
  from the held weapon to the logged one, which is what the stock kill line HLStatsX already
  stores in `hlstats_Events_Frags` says. Hits and damage still book to the held weapon: a
  non-lethal hit has no `DeathMsg` to correct it.
- No wire field, schema ordinal, native, forward signature or migration moves.

The hold is `modules/dod/dodx/KTPKillHold.h`, plain values only, and
`scripts/test_kill_hold.cpp` drives it with the Lane B pairs. Its negative control is the
pre-fix flow (report at once with the held weapon), which fails 11 checks; the fix passes
all of them.

### Fixed - dodx: objective points taken with a weapon that never fired are logged again

`CPlayer::updateScore` credits the objective-score delta to `weapons[current]` -- the weapon
held when the engine's `ObjScore` message arrives -- and to `weapons[0]`, the aggregate slot.
`get_user_wstats` then refused to return any row whose `shots` was zero, and
`plugins/dod/stats_logging.sma` walks weapons from index 1, so the aggregate is never read
either. A cap taken while holding a weapon the player had not fired that half therefore
reached no `weaponstats` line at all.

Measured 2026-10-05 on 2026-10-04's matches across all 24 instances: 73 of 700 scoring
player-halves had a `weaponstats` score sum below the last `KTP_SCORE_EVENT` total, always
short and never over. That direction is what the mechanism predicts -- points can only be
dropped, never invented -- and it is not the `savedScore` bug (#120, verified fixed the same
day), whose signature was a negative delta after a half restart.

`get_user_wstats` now returns a row when `shots` OR `points` is non-zero. The shot and hit
counters downstream are already zero-guarded, so a shots-zero row adds a score and nothing
else: `hlstats.pl`'s `$g_ktpScoreAccum` picks the points up and `doEvent_Statsme` increments
nothing it did not increment before.

`get_user_wlstats` and `get_user_wrstats` carry the identical gate over the life- and
round-scoped tables and are deliberately untouched: no plugin under `plugins/dod/` calls
either one, so the same defect is latent there rather than live, and widening a module
change that reaches 24 instances buys nothing.

### Added - 1.38.0: the producer half of the telemetry causal links

Migration 054 added the columns and the daemon learned to read them; nothing emitted them, so
`causal_parent_life_sequence` and `causal_parent_frag_sequence` were NULL on every row by
construction. `ktp_stats_capture.inc` now emits the two wire properties that fill them:

```
"<player>" triggered "frag_context" against "<victim>" with "<weapon>" .. (causal_parent_life ..)
"<player>" triggered "assist" against "<victim>" .. (causal_parent_life ..) (causal_parent_frag ..)
```

One DODX death hook observes the victim's life end, then the non-teamkill frag, then each assist, so
the life-end key is available to the frag and to every assist and the frag key is available to every
assist. That ordering is the whole point: these links are producer-observed, and a consumer is
forbidden from manufacturing one from a nearest timestamp or a common player pair.

- `ksc_emit_life_boundary` and `ksc_emit_frag_context` publish their minted sequence through an
  out-parameter, and `ksc_on_death` threads it: life key in to the frag, frag key out to the
  assists. The default-valued reference keeps the three other boundary call sites unchanged.
- A KEY IS PUBLISHED ONLY ONCE ITS OWN MARKER IS QUEUED. A dropped boundary or a full ring leaves
  the children parentless rather than pointing them at an event the daemon never receives, which is
  what the spec asks for on a dropped frag marker.
- ONE APPENDED SUFFIX, NOT A MATRIX. The assist line has four position variants and the frag two;
  threading a parent through each format string would have multiplied them into sixteen. A single
  `ksc_causal_suffix` renders the properties once per death group and `add()` appends it after
  whichever variant was formatted.
- A SEQUENCE OF 0 LEAVES THE PROPERTY OFF THE LINE. 0 is what an untracked emit carries and it is
  also a legal `producer_sequence`, so a literal `0` on the wire would be read downstream as a real
  parent. Only a positive value renders; the daemon's own `ktpLinkSeqOrNull` makes the same cut from
  the other side, so the two halves fail in the same direction.
- No `KSC_SCHEMA_CONTRACT` bump and no new capability name. These are two extra properties on two
  existing streams, and an old daemon ignores a property it does not know -- so a producer ahead of
  its daemon loses the links and nothing else. The deploy order is still migration, daemon, producer.
- Width: the worst-case `frag_context` marker measures 922 bytes and the worst-case `assist` 573,
  against the 997 that survives `Log_Printf` whole -- not the 1,024 of `KSC_BUF_LINE_LEN`, which is
  the plugin buffer and 27 bytes too generous. `test_clocked_frag_and_assist_lines_fit_general_buffer`
  now builds both worst cases with the suffix (and with the yaw/pitch and sequence fields it had been
  missing), and KTPHLStatsX's `selftest-frag-context.pl` carries the 997 pin.

### Added - 1.37.0: a shot that hit nobody now records something -- the `shot_miss` stream

`dodx_get_shot_miss` and `dodx_get_shot_traces` shipped in dodx `2.7.33.6004` and nothing called
them, so the one population the counterfactual work needs most left no record at all. Every
diagnostic field on the shot row is stamped from inside the player-hit filter, so a miss carries
sentinels across the whole group and the ray is lost with them.

`ktp_stats_capture.inc` now emits a second marker beside the shot row:

```
"<player>" triggered "shot_miss" (weapon_id ..) (matchid ..) (half ..) (game_time ..)
(event_epoch ..) (sequence ..) (shot_sequence ..) (cmd_traces_any ..) (trace_frac ..)
(trace_flags ..) (trace_ent ..) (trace_weapon_id ..) (ray_start "x y z")
(ray_aim "x y z") (ray_end "x y z")
```

`shot_sequence` is the shot row's own sequence, which is where this row's map, position, angles
and weapon state already live -- so neither is duplicated here.

- A SECOND MARKER RATHER THAN MORE FIELDS, and that was measured:
  `test_shot_wire_line_fits_shot_buffer` puts the shot line's worst case under fifty characters
  below the ceiling where ReHLDS's `Log_Printf` truncates it, and the ray alone is three
  coordinate triples. No version of this fits on that line.
- Its own ring (`KSC_SHOT_MISS_BUF_*`, 512 entries, 1 s flush, own drop and truncation
  counters), because `KSC_SHOT_BUF_MAX_ENTRIES` was sized against a measured burst and a second
  line per actuation would have halved that margin without re-measuring it. The ring costs
  `ENTRIES * LINE_LEN * 4` bytes: measured **+1.3 MB** of plugin data size against the same
  `amxxpc`. Worst-case line 577 bytes against a 640 buffer, pinned by
  `test_shot_miss_wire_line_fits_buffer`, which derives the bound from the live format string.
- Read order is load-bearing. `dodx_get_shot_traces` is non-destructive and
  `dodx_get_shot_miss` consumes its stash, so the count is taken first. Either stash succeeding
  is enough to emit -- they are separate stashes on the same cmd, and gating on the ray alone
  would discard a count that survived without one.
- No hitscan gate, matching how `dodx_get_shot_rewind` is read on the shot row: the ray and the
  count belong to the usercmd, not to a weapon. Rides `ktp_stats_shot_detail`, so it is off in
  ordinary production like the rest of the diagnostic tier.
- An absent ray reaches the daemon as an EMPTY coordinate field, never `0 0 0` -- the origin is
  a legal world coordinate, so a zeroed triple would read as a measurement. Coordinates are
  integer world units, the same shape and precision `ksc_origin_str` already uses, so a ray
  start is directly comparable with the shot row's position; they are clamped to the world bound
  only so the wire field has a provable width.
- `trace_flags` bit3 says the cmd's first trace hit a PLAYER, in which case it was not a miss at
  all. Those rows are kept rather than suppressed: the native declines to make that call and a
  producer-side filter would make the table's population depend on a guess. Filter on bit3.
- No `KSC_SCHEMA_CONTRACT` bump, following the move census: a stream is gated by its CAPABILITY
  bit, so a producer ahead of its daemon loses only this stream instead of having its whole
  manifest refused.

The KTPHLStatsX side adds the handler and the table; its migration runs before its daemon.

### Changed - 1.36.0: voice commands and hand signals are allowlisted, not prefix-matched

`ktp_stats_capture.inc` emitted any client command starting `voice_` or `signal_`, minus two
named exclusions. The daemon drops a code `hlstats_Actions` does not carry, so every token a
player invents with a bind was logged, counted once as an unresolved action and thrown away --
and that already happened: `voice_bazooka` is nobody's command and is the one unresolved code
KTPHLStatsX migration 048 had to explain. A deny-list also admits by default, so any future
`voice_*` or `signal_*` the game or a client adds arrives pre-approved.

Emission now consults the 43 codes the daemon actually resolves: the 27 voice names are read
off the voice-menu slot table that was already in the file (the same set migration 045 seeds,
verified equal in both directions), and the 16 hand signals from migration 048. `voice_menu<N>`
and `voice_serverdebug` are no longer special-cased -- neither is in the list, so both fall out
where everything unseeded does.

No schema change, no new log line, no stream. Nothing that was being recorded stops being
recorded; only codes the daemon was discarding stop being sent. Guarded by
`scripts/test_voice_signal_allowlist.py`, which fails if the forward can reach the emit without
passing the allowlist.

### Added - 1.35.0: own-weapon kills -- killed with the gun you dropped

A hidden fun stat: a player killed with their OWN gun, one they spawned with, dropped (death or the
drop key) and somebody else picked up. Logged as `"<killer>" triggered "own_weapon_kill" against
"<victim>" with "<weapon>" (attacker_position ..) (victim_position ..) (owner_drop "death"|"drop")
(since_drop_s "<s>")`, a player-vs-player action (KTPHLStatsX migration 051), untracked like the voice
lines; not a stream, no schema bump.

No entity identity is needed. DODX's `dod_client_weaponpickup` is polled off `pev->weapons` and is
silent at spawn and at death (either side of the diff being 0 returns early), so it reports exactly
the mid-life drops and pickups. `ktp_stats_capture.inc` keeps an owner stamp per carried primary
(spawn = own), puts every primary a player dies with or drops on a ground list with its stamp and
origin, and on a pickup claims the nearest ground gun of that type within 256 units. The stamp is the
FIRST owner's userid, so a gun that changes hands twice still belongs to whoever spawned with it.
The ground list clears on a round restart, a half boundary and the capture kill switch. Weapon ids
>= 32 (scoped FG42, folding carbine, scoped Enfield) fall outside the 32-bit weapons diff and are not
tracked; no KTP class carries one.
### Added - 1.34.0: each hit records how far the rewind moved its victim (`tgt_shift`)

When a shot hits, the shot row now carries `tgt_shift`: how far the shooter's lag-compensation
rewind had moved the victim from where the victim really was, in world units. It is the "died
behind the wall" a victim feels, measured per hit. In 15 12-mans settings changed neither
registration (99.97%) nor the rewind's reach, and the rewind ran about 100 ms deep at the median.
This field says what that depth costs the player on the other end. On LAN it is a few units.

- dodx resolves the engine's new named API `ktp_rewind_shift_v1` (KTP-ReHLDS,
  `public/resdk/engine/ktp_rewind_shift_api.h`, a byte mirror) next to `ktp_rewind_v1`, each
  under its own name. It stamps the value in `KTPCaptureShotGeom` with the rest of the target
  group, inside the shooter's rewind window, where the engine still holds both origins.
- New native `dodx_get_shot_target4(id, weapon, target[23])`: target3's 22 cells plus
  `[22]` the shift, clamped 0-9999, or -1 on an engine without the API. It is a new name, not a
  widened target3, for the usual skewed-pair reason. target3 stays registered.
- The shot line appends ` (tgt_shift "%d")` after `rw_want`. The worst-case line still fits
  the 960 buffer (pinned by `test_shot_wire_line_fits_shot_buffer`). No `KSC_SCHEMA_CONTRACT`
  bump: the daemon reads shot properties by name and stores NULL when one is absent. The
  KTPHLStatsX side adds the column (its migration runs before its daemon).

Ships with dodx in the same nightly swap as this plugin. A plugin without the module fails to
load on the missing native, as target3 did. The value stays -1 until the engine wave that
carries `ktp_rewind_shift_v1`.

### Added - 1.33.0: voice-menu picks are counted, and kept apart from bound keys

Most players send a voice command through DoD's server-drawn voice menu, not a bound key:
`voice_menu1`..`voice_menu3` opens the menu and the pick arrives as `menuselect <slot>`, which
names no voice at all. The 1.28.0 hook therefore saw only bound-key presses (the daemon's only
unresolved codes since 10-22 were exactly voice_menu1/2/3). The hook now remembers which voice menu
a player opened and, on the next `menuselect` within 10 s, logs the voice that slot plays as
`voicemenu_<name>` -- its own action family (KTPHLStatsX migration 049), so the database records
whether each command came from a bound key (`voice_*`) or the menu (`voicemenu_*`). An open AMXX
menu takes precedence: the pick was for it. The 27-slot table is dod.so's own order; Lane B checks
every slot against the `#Voice_subtitle_*` the game sends. Not a stream, no schema bump.

### Fixed - 1.32.1: the voice hook no longer logs menu-opens the actions table deliberately excludes

`client_command` filtered on the bare `voice_` prefix, so `voice_menu1`, `voice_menu2` and
`voice_menu3` were logged too. Those are the console commands that OPEN a voice menu, not picks:
KTPHLStatsX `migrate_045_voice_command_actions.sql` seeds the named commands and says in its header
that `voice_menu` and `voice_serverdebug` "are also in that binary but are not voice-menu picks and
are deliberately left out". The hook never implemented that exclusion and its comment claimed there
was no other `voice_` string, so every press reached the daemon as an action it cannot resolve,
tallied once per process lifetime and discarded.

Measured on the fleet logs before the fix: voice events are absent on every day from 2026-10-03 to
10-21 and present from 10-22, the day 1.30.0 carried the 1.28.0 hook live, so this is the hook's own
output rather than a long-standing gap. A menu-open does not predict a pick either — a named voice
command follows one within ten seconds in well under one press in a hundred, and more players press
a menu key than ever send a command, with repeats inside three seconds commonplace. Nothing of
value was being dropped; the daemon was being asked to resolve a keypress.

### Added - 1.32.0: hand signals counted alongside voice commands

The `client_command` hook that logs `voice_*` presses (1.28.0) now also accepts the `signal_*`
prefix: DoD 1.3 sends each hand signal (`signal_yes`, `signal_grenade`, 16 in all, read from
`dod.so`) to the server as a plain client command exactly like a voice-menu pick. One
`"<player>" triggered "<command>"` line per press through the untracked ring; KTPHLStatsX
migration 048 seeds the 16 codes (reward 0, PlayerActions only). Same rules as voice: not a
stream, no schema bump, sanitised, honours the kill switch.

### Added - 1.31.0: the move census completes its time ledger, and landings leave the crouched cadence row

Two nights on 1.29.0's columns (coordination `research/movement-sound-signature`, §6) showed
100% of crouched time above 100 u/s sitting in windows that also held airborne-crouched time,
with 7-34 "cues per second" in the fast crouched buckets -- far past any cadence the step
timer allows. Those are landing steps: `PM_CheckFalling` zeroes the timer and plays one on
touchdown, and the hook reads "crouched, fast" at that instant. The live quiet-movement
pattern is the duck-jump chain, and the row could not price it, because airborne time was
only recorded when the player ducked up there.

- `air_ms_standing` -- milliseconds airborne while NOT crouched, by speed bucket. With
  `air_ms_ducked` the four time histograms now cover every state, so distance covered per
  emitted cue can be summed per window.
- `steps_ducked` now counts only steps emitted with the player on the ground at the previous
  command (`v.flags & FL_ONGROUND`, pmove's write-back). A landing is a cue the opponent
  hears and stays in `steps_ground`; it is not cadence and no longer inflates the crouched row.

**The line budget was measured against the wrong ceiling and this fixes it.** The census
line leaves through `log_message()`, and ReHLDS's `Log_Printf` holds 1,024 bytes INCLUDING
its 25-byte timestamp, so 997 characters is the most that arrives whole -- the 2026-10-20
derivation ("999 of 1,023 fits") was 2 over at worst case. Room for the new field was made
without touching a shipped field's name or meaning: `KTPMove::WIRE_MAX` drops from 999,999
to 99,999 (a 30 s window cannot put more than 30,000 ms in a bucket, and no count comes
near the ceiling), and the selftest's worst-case player string is pinned at the engine's
own name limit rather than the buffer size. KTPHLStatsX's `selftest-move-census.pl` carries
the derivation and the 997 pin. The line is now full for practical purposes; the next field
needs a second marker.

No schema ordinal and no capability change: the field is appended and named, so a daemon
without migration 047 stores the row without it.

### Fixed - dodx: a frag carries the weapon the engine logged, not the one the attacker is holding

The Damage hook resolved the kill weapon from `pAttacker->current`: the attacker's held
weapon at the moment the VICTIM's `Health` message arrives. HLSDK-lineage DLLs send that
message from `UpdateClientData` — the PreThink of the next usercmd, on a slot that has
stopped running commands because its owner is dead — so the weapon it names is read a
usercmd after the kill and can be one the engine never logged.

That name is load-bearing. `hlstats_Events_Frags` is joined to the frag-context marker on
the weapon, so a disagreement reports as a row that does not exist: observed producer
`mp44` and `mp40` against engine `kar`, and producer `bar` against `garandbutt`
(KTPHLStatsX `CLAUDE.md`, § a `frag_context` no-row can be a WEAPON DISAGREEMENT). The
daemon cannot absorb it — there is no alias relation between `mp44` and `kar`, the broad
weapon fallback is refused in that alias map's own comment because it can steal an
unrelated frag, and the `mortar` escape only catches an UNRESOLVED slot, never a
resolved-but-wrong one.

`Client_DeathMsg` already resolves the engine's own logname to a weapon index, melee and
butt variants included — `garandbutt`, `bayonet`, `enf_bayonet` and `k43butt` each carry
their own `logname` in `weaponData`. That index is now recorded per victim, and the Damage
hook's death branch uses it for both `saveKill()` and the `client_death` forward. An
unknown logname resolves to weapon 0, which is DODX's unresolved slot rather than a weapon,
so it is not recorded and the held-weapon read stands.

**The record is keyed on the life, not on a clock.** `g_deathCountedThisLife` is false
until a death in the current life has been reported, so a record left from an earlier life
cannot be picked up by the next one — which matters because the Damage hook ticks the
observed-deaths tally *after* it reports, so the tally alone would still match a previous
death when the Damage hook wins the race. The tally is checked alongside the gate, and the
read is destructive, so no record outlives the death it belongs to.

**Which ordering this reaches, stated rather than implied.** A record exists only once
`Client_DeathMsg` has reported, so the Damage hook can consume one only when it is the
SECOND report for that death — the late-`Health` path already written up as
`Client_DeathMsg`'s KNOWN LIMITATION. When the Damage hook reports first it suppresses
DeathMsg, nothing is ever recorded, and behaviour is unchanged. So this makes a duplicated
pair AGREE on the weapon rather than removing the duplicate: the two `client_death`
forwards on that path stay, and so does each dedup window. What changes is which weapon a
report carries, never how many reports fire. No wire field, no schema ordinal, no native
and no forward signature moves.

### Added - 1.30.0: the aim-vs-transmission sensor finally has a reader

The tier-2.7 pack-visibility counters have been recording on every instance since
`dodx` 2.7.28 and nothing read them: `dodx_get_aim_vis_stats` resolved to the module, its
config, the include that declares it, the README and this file, and to nothing under
`plugins/`. The hook registers unconditionally wherever the engine exposes the packet
hookchain, so the instrument was not dormant -- it was sampling and discarding. This is the
read half.

`ksc_aim_vis_flush_task` emits one `aim_vis` marker per thirty seconds per player who aimed
at a live enemy at all, in read-ship-reset order -- the reset is a separate native precisely
so a failed flush cannot discard the interval that justified it. A player who never put a
crosshair on an enemy produces no row, and a window with nothing in it emits nothing.

**Three counts, not two, and the row is useless without all three.** `samples_known` is the
denominator; `samples_unpacked` is the subset of it whose enemy had been transmitted to that
client at no point inside the per-sample lookback; `samples_unknown` got no answer and
belongs to neither side. There is no packed count on the wire and nothing derives one by
subtraction: PVS is leaf-based and entities stay packed behind walls, so the complement
measures level topology rather than a player. The denominator travels in the same line as
the numerator for the reason the move census ships both its halves together -- an unpacked
count on its own reads as an accusation against anyone who had a busy session.

**No threshold, no ratio, no conclusion**, here or anywhere this stream reaches: there is no
cut point in the module, the producer, the wire or the schema, and the only reader allowed to
hold one is private. `recorder_live` is carried per row rather than assumed, because a 0
means every sample landed in unknown and the row says nothing about the player.

`interval_ms` is this flush window; `window_ms_*` is the per-sample lookback, which is
derived from the player's own ping. The two are different quantities in the same line and the
names are all that separate them -- `ktp_move_census` has a column called `window_ms` that is
its flush interval.

The window closes on the half as well as on its timer, so the samples between the last tick
and a boundary are emitted rather than discarded, and it re-anchors at go-live so warmup
cannot land in the match's first row.

No `KSC_SCHEMA_CONTRACT` bump: `aim_vis` joins `KSC_CAPABILITIES` at the existing ordinal.
An unknown schema gets a producer's whole manifest refused and takes every other capture
stream down with it for the half; an unknown capability loses only itself. The destination --
`ktp_aim_vis` (KTPHLStatsX migration 042) and `doEvent_KTPAimVis` -- shipped first, and the
daemon validates the field order and widths this line emits.

### Added - 1.29.0: the move census says WHEN a crouched footstep sounded, and when the timer made silence

Two histograms join the `move_census` line, both over the same horizontal-speed buckets
as the time rows and both measure-only:

- `steps_ducked` -- ground footsteps the sound hook saw while the player was `FL_DUCKING`,
  bucketed by the speed he carried at emission. Against `ground_ms_ducked` the same cell is
  "sounds per second crouched at that speed". Standing steps are `steps_ground` minus this
  row's sum; they were not given their own row because the line budget holds exactly two.
- `ground_ms_ducked_silent` -- crouched ground time spent inside a step-timer window whose
  opening reset played no footstep. DoD's `pm_shared` restarts `flTimeStepSound` BEFORE
  `PM_PlayStepSound` decides to skip (prone, `mp_footsteps`, horizontal speed <= 100), so a
  reset taken slowly buys the whole next window silent at any speed. This row is where
  that time lands. A subset of `ground_ms_ducked`.

The hook already received stance and velocity; it now hands them to
`KTPMoveStats::NoteGroundStep`. The sampler learns whether the last observed timer rise
had a step beside it by comparing `stepsGround` against its value at the previous rise --
the sound is played in the same pmove that resets the timer, so the hook has counted it
by the sample that sees the rise. Both paths are exercised in `scripts/test_move_accum.cpp`.

`KSC_MOVE_MAX_BUCKETS` drops from 8 to 6, the module's actual count: with two more
histograms the 8-bucket worst case is 1,097 characters against a 1,023 budget, and at 6 it
is 999. KTPHLStatsX's `selftest-move-census.pl` mirrors both numbers and fails first. No
schema ordinal and no capability change: the fields are appended and named, so a daemon
without migration 046 stores the row without them.

### Added - dodx: `dodx_get_shot_miss`, so a shot that hit nobody records its ray

`KTPCaptureShotGeom` is reached from exactly one place, nested inside the branch that
requires the trace to have hit a client, and that branch returns unconditionally. So a
shot whose trace resolved against the world stashed no geometry, no target state and no
ray at all — the one case the counterfactual work needs most. `dodx_get_shot_traces`
(above) made the cmd's trace *count* readable on that path; a count says a trace
happened and nothing about where it went.

`DODX_OnTraceLine`'s shooter-only branch runs ahead of the player-hit filter and already
has `v1`, `v2` and `ptr` in hand. It now stashes them, first-wins per cmd, into a new
independent seq/consume pair keyed on `cmdSeq` — the key a shot with no target can still
carry — read back by `dodx_get_shot_miss(id, ray[13])`: the ray's start, its aimed end,
where it stopped, the trace fraction, a flag bitfield and what it resolved against.

**Nothing in the capture is derived.** No `sqrt`, no `acos`, no engine call: that branch
runs per TRACE, not at shot rate, and the whole reason the existing geometry capture may
use trigonometry is that it runs at 1/1500th the frequency. Coordinates are copied
verbatim from the TraceLine arguments, in engine world units, on no clock; the only
arithmetic is the fraction's fixed-point clamp. The already-stamped path is one compare,
kept at the call site as well as inside `stampMiss` so it does not even deref the hit
edict.

⚠️ **`ray[0]` is not `target[8]`.** Same unit (`flFraction` ×10000) and a different
sample: `target[8]` is the player-hitting trace the geometry stash captured, `ray[0]` is
the cmd's first shooter-owned trace, and on a cmd that produced both they can disagree.
⚠️ **`ray[1]`'s bit positions deliberately do not mirror `target[9]`'s.** That field's
bits 2 and 3 read the hit entity's own `solid` and `takedamage`, which on a trace that
resolved against the world describe worldspawn — reusing those positions would have left
two bits that look like data and measure nothing. The new field has its own layout and
four free bits.

⚠️ **What it does not say:** the sample is the cmd's FIRST shooter-owned trace, which is
not provably the bullet's — the bullet traces in PostThink and a shooter-owned trace from
player Think or a touch handler runs earlier in the same cmd. `dodx_get_shot_traces` is
the control: a count of 1 means the cmd produced only this trace. `ray[1]` bit3 says the
sample hit a player, in which case the cmd's first trace was not a miss at all.

⛔ **No wire field, no column, no schema bump, no migration, and nothing calls it.** Every
existing native keeps its bytes and its semantics; the ray is cleared by `reset()` and
deliberately *not* by `resetTarget()`, because it is the record of a shot with no target
and nothing on the target path may own its lifetime. Pinned by the test.

Test: `scripts/test_shot_miss.cpp` (CI, with a negative control, same two-pass convention
as `test_shot_alltraces.cpp`) — the `0 == 0` trap, a hit-nobody shot reading its ray with
no target or geometry stamped, aimed end against impact point, first-wins through
`stampMiss` itself with no outer guard in front of it, the destructive read, a refusal
that consumes, independence from `consumeTarget()` and `resetTarget()` in both
directions, the hit stash left untouched, the fraction's floor and ceiling including NaN,
and one meaning per flag bit.

### Added - 1.28.0: voice-menu commands counted as generic player actions

`stats_logging` now hooks the `client_command` forward and, for any command
prefixed `voice_`, buffers one `"<player>" triggered "<command>"` line through
the untracked capture ring. DoD 1.3 sends each voice-menu pick to the server as
a plain client command, so this sees every one before the game DLL plays the
sound. The daemon's stock PlayerAction path records the line against the live
match once KTPHLStatsX migration 045 seeds the 27 commands `dod.so` handles by
name as `hlstats_Actions` rows (reward 0, PlayerActions only). Not a capture
stream: no sequence, no health row, no `KSC_CAPABILITIES` entry, no schema
bump. The command string is passed through `ksc_wire_sanitize` before it is
quoted, and the hook honours the `ktp_stats_capture` kill switch.

### Added - dodx: `dodx_get_shot_traces`, so a shot that hit nobody can report its trace count

`DODX_OnTraceLine`'s shooter-only branch already counts every trace the shooter owned in
the cmd, whatever it hit, ahead of the player-hit filter. That count was unreadable on the
one case it exists for. `allTraceCount` is exposed only as `out[11]` of
`dodx_get_shot_target` / `target2` / `target3`, and all three return 0 early on
`sg.tgtSeq == 0` and then gate the field itself on `allTraceSeq == tgtSeq`. `tgtSeq` is
stamped in exactly one place, inside `KTPCaptureShotGeom`, which is called from inside the
branch requiring `ptr->pHit` to be a client — so a trace that resolved against the world
never stamps it, every target native refuses before reading, and the collected count is
discarded.

⚠️ **The failure was silent in the expensive direction:** the counter increments, the column
exists, and the read returns a well-formed 0 that cannot be told apart from one trace with
nothing to report.

`dodx_get_shot_traces(id, traces[1])` reads the same counter keyed on **`cmdSeq`**, which is
what a shot with no target can still carry. Non-destructive, unlike the target and rewind
natives: the counter is still accumulating inside the cmd, so consuming it would restart the
count at the next trace, and `out[11]` already reads the field without consuming it. It
returns 0 with the cell at `-1` when this cmd carries no count, which is the distinction
`out[11]` cannot express. `allTraceSeq == 0` is checked explicitly, because `cmdSeq` is 0
before the first cmd and an equality-only key would report the uninitialised counter as this
cmd's.

⛔ **Read path only — no capture-site change, no wire or schema movement, and nothing calls
it.** Every existing native keeps its bytes and its semantics; `consumeTarget()` clears only
`tgtSeq`, so a target read still leaves the count readable, and `resetTarget()` still takes
it so a new target stash cannot inherit a stale cmd's traces. Both are pinned by the test.
The capture call at the shooter-only branch that the zero-spread counterfactual also needs is
a separate, deliberate change in a producer queue that is held; what this removes is the
constraint that would have made it read 0 after landing.

Test: `scripts/test_shot_alltraces.cpp` (CI, with a negative control, same two-pass
convention as `test_shot_rewind.cpp`) — the `0 == 0` trap, a hit-nobody shot reading its
count with no target stamped, the non-destructive read continuing to accumulate, no
inheritance across cmds, survival of `consumeTarget()`, clearing by `resetTarget()`, a
stamped count of 0 being a measurement rather than an absence, and the bound the wire needs.

### Fixed - extension mode: per-map configs now run on every map, not only on a process's first one

`CoreConfig`'s latches are reset by `CoreCfg.Clear()`, which is called from
`C_ServerDeactivate_Post` — a Metamod-only path. Extension mode re-implements the map-change
lifecycle in `SV_InactivateClients_RH` and `KTPAMX_ReloadPlugins()`, and neither cleared
`CoreCfg`. So `m_ConfigsExecuted` was latched true by the first map's 6.1 s timer and stayed
true for the life of the process: `OnMapConfigTimer()` returned at its first line on every
subsequent map, `ExecuteMapConfig()` was never reached again, and `configs/maps/<map>.cfg`
stopped being executed after the first map. `OnConfigsExecuted` stopped firing with it.
`KTPAMX_ReloadPlugins()` now clears `CoreCfg` alongside the other per-map state and re-arms
the timer after `plugin_cfg`, which is what `C_ServerActivate_Post` does in Metamod mode.

Measured on the fleet before the fix, from the hosts' own logs rather than from reasoning
about the call graph: across 14 sessions of the two maps that have a per-map config
(`dod_orange`, `dod_pandemic_aim`), on 8 instances between 2026-09-22 and 2026-10-11, not one
of the four cvars those configs set (`mp_forcecamera`, `mp_forcechasecam`, `mp_timelimit`,
`mp_limitalliesgarand`) changed during the session or differed at the next map load. The
engine writes a `Server cvar` line for each of them at every map load and on every change, and
the same instrument caught unrelated `mp_timelimit` changes inside three of those sessions, so
the absence is a measurement and not a blind probe. Both config files have been in place since
2026-09-15/16, before every session counted.

Nothing else on the fleet is affected today: `configs/maps/` holds only those two files, no
`prefix_dod.cfg` exists, and no loaded plugin registers `OnConfigsExecuted`.

One extension-mode divergence is deliberately left alone here, by source reading and not
measured live: `amxx.cfg` is executed once per process in extension mode
(`KTPAMX_InitAsRehldsExtension`) where Metamod mode re-executes it per map from
`C_ServerActivate_Post`. Widening this change to cover it would re-exec the main config and
every `AutoExecConfig` file on all 24 instances at every map change, which is a separate
decision.

### Added - a test for the amxxpc plugin image zero-init, which shipped without one

The zero-init that made compiled plugins reproducible is one character — the `()` on
`new char[size]()` in `ReadFileIntoPl()` — and nothing held it in place.
`scripts/test_amxxpc_image_zeroinit.py` (CI, with `--selftest`) locks it, the ordering
against the `fread`, the sizing that makes the read short in the first place, and the
comment that is the only local explanation for the `()`.

⚠️ **A build-it-twice-and-compare test is not the gate, and the reason is worth carrying.**
The tail only varies between runs when the heap it comes off varies. Re-measuring #131
today with the `()` removed and everything else pinned — same clone, one `amxxpc`, one
`amxxpc32.so`, the git SHA and `KTP_BUILD_TIME` both fixed — gave **one** md5 across three
back-to-back builds, not three: on this workstation the unread tail held recycled compiler
text (`break ; 444`, `pushaddr fffffd7`) rather than the pointer-shaped heap the issue
observed, so it was uninitialised but deterministic. **A reproducibility test would have
passed on the broken tree.** What the artifact's reproducibility actually rests on is that
the tail cannot hold anything, which is a property of the allocation.

The defect itself reproduces exactly either way, and that is what the gate is for: with the
`()` removed, every byte of the image past the end of the debug tables is non-zero; with it,
every one of them is zero, and the two inflated images are otherwise byte-identical and the
same length — the format-neutrality claim, re-measured rather than restated.

### Fixed - amxxpc: compiled plugins no longer carry uninitialised heap, so they rebuild to the same md5

`amxxpc`'s `ReadFileIntoPl()` sizes the plugin image as `AMX_HEADER.size + AMX_DBG_HDR.size`,
allocates that with `new char[size]` and `fread`s the `.amx` into it. `AMX_DBG_HDR.size`
overstates what `sc6.c`'s `append_dbginfo()` actually wrote, so the read is short by that
difference and the unread tail of the buffer shipped into the `.amxx` as raw heap. The
buffer is now zero-initialised.

Measured on `KTPScoreTracker` with the build SHA and `KTP_BUILD_TIME` pinned, three builds
back to back on one `amxxpc`: before, three distinct md5s and three distinct sizes
(9,083 / 9,089 / 9,088 bytes), with 3,338 bytes of the image past the end of the debug
tables holding 32-bit-pointer-shaped values that moved between runs. After, one md5 and one
size (8,410 bytes) across three builds, and that trailing region reads as all zeros.

This is why the defect looked plugin-dependent. Every plugin has such a tail, and its size
scales with the symbol count, but a large plugin's image allocation is served by fresh
`mmap` pages rather than the `brk` heap — so the tail is already zeros and the artifact was
already reproducible. `KTPMatchHandler` (1,462,394-byte image, 48,785-byte tail) and
`stats_logging` (4,294,974-byte image, 24,643-byte tail) build to byte-identical md5s
before and after this change, which is the evidence that nothing else moved.

Format-neutral by construction: `AMX_HEADER.size`, `AMX_DBG_HDR.size` and the container's
`imagesize` are unchanged, and the runtime's `dbg_LoadInfo()` walks the debug tables by
their header counts and never reads past them, so the tail's content was never interpreted.

The sizing defect itself is upstream of this and deliberately not touched here:
`append_dbginfo()`'s first pass adds `sizeof(AMX_DBG_SYMBOL) + strlen(skipwhitespace(name+1))`
per symbol, but that string is the whole remainder of the `sclist.c` debug record
(`S:%08x %x:%s %08x %08x %x %x` plus any array dimensions), not just the name the second
pass writes. That accounts for 21 bytes per symbol plus the dimension text, which matches
the measured tails on all three plugins above. Correcting it would change
`AMX_DBG_HDR.size` and every artifact's bytes, so it belongs in its own change with its own
review.

### Fixed - 1.27.2: the CP reads at the producer boundary no longer abort the forward

`DODX_OnChangelevel` calls `mObjects.Clear()` from the `PF_changelevel_I` hook, so from
that moment until the next map's `DODX_InitCPFromEntities()` every CP index is out of
range while the plugin's cached `g_kscFlagCount` still holds the old map's. The boundary
reset then walks the old map's flags and `dodx_area_get_data` raises `AMX_ERR_NATIVE`
("CP index out of range"), which halts the executing public and discards the rest of it.

Both CP-indexed reads reachable from a boundary are now gated on the module's live
objective count:

- `ksc_cap_progress` -- the single chokepoint every `KTP_OBJECTIVE_ATTEMPT` emit passes
  through, reached from `ksc_objective_reset_all(true)`. With no CP data it returns the
  `progress = -1` "no capture area" sentinel the function already documents and the
  daemon already stores as NULL, instead of aborting.
- `ksc_emit_break`'s `CA_time_remaining` read. Defensive only -- a break needs a live
  death event -- and it falls back to `0.0` rather than `-1.0` because `break_context`'s
  daemon parser accepts non-negative only, so a negative there would land as
  `KTP_BAD_PROPERTY` rather than NULL.

The count comes from `dodx_objectives_get_num()`, not `g_kscFlagCount`: the cached copy is
exactly what is stale in this window.

**What this recovers is one row per occurrence, not a half of stats.** `ksc_emit_duels`
runs after the aborting call, and on a half that logged two of these the game log still
carried its full duel and capture-health sets -- the flush was never at risk. What was
lost is the terminal `KTP_OBJECTIVE_ATTEMPT (stop_reason "context_reset")` row for the
flag being contested at the boundary, plus the tail of `plugin_end`'s `ksc_shutdown()`.
The abort is also why it logged twice per boundary rather than once: `ksc_objective_clear`
runs after the emit, so the first abort left the attempt flag set and the `plugin_end`
path hit the same flag.

⛔ **Producer-only change; no schema, wire or capability movement.** `KSC_SCHEMA_CONTRACT`
is unchanged and so are the markers' fields. The guard can only fire in the window where
the CP objects have been cleared and the next map has not built them, so it cannot change
behaviour on any live map.

### Fixed - 1.27.1: the move census window now closes on the half, not only on its own timer

`ksc_move_flush_task` resolved trackedness once per tick and emitted whatever the module
had accumulated since the previous tick. Trackedness flips between ticks, and nothing
reset the module's counters at the flip, so two things were wrong in rows already stored:

- **The first row of every half carried warmup.** The loop's `if (!tracked)` branch was
  commented as preventing exactly this, and it cannot: during warmup each tick reset and
  emitted nothing, then the first tick after go-live emitted the counters from the
  previous tick onward -- warmup tail and match head in one row, with `window_ms`
  describing the whole span as if it were match time.
- **The last row of every half was dropped.** Go-live's mirror image: the tick after the
  context closed found no context and reset, so the movement between the final tick and
  the boundary was discarded rather than emitted.

The window is now closed at the two edges where trackedness actually flips, which are the
only ones: `ksc_activate_producer_context` (warmup -> live) and `ksc_close_producer_context`
(live -> no context). The emit body moved to `ksc_move_flush_window`, which takes
trackedness as a parameter rather than re-deriving it -- `ksc_event_context()` is what
*activates* a context, so a boundary hook that called it would re-enter the boundary that
called the hook. The task resolves the context first and then calls the same function, so
a tick that itself triggers activation closes the warmup window before opening the match's.

A window closed at a boundary is shorter than the tick interval, which is a real
measurement and not the `window_ms 0` "boundary unknown" case; the half-end row is charged
to the half's `ktp_capture_health` counters because it is buffered before the drain.

**Untracked windows are still not emitted, and the reason is not the boundary.** The
daemon refuses them: every manifest-gated stream is keyed on `(matchid, half)`, no
manifest exists for a window belonging to no half, and `ktpCaptureManifestAuthorizes`
drops the marker at dispatch. So the gate was never one-sided -- making the state
reachable needs an authorization decision on the daemon side, not a producer change, and
`migrate_038_move_census.sql`'s claim that "the daemon is fully prepared to store both" is
wrong and should be corrected there.

⛔ **Producer-only change; no schema, wire or capability movement.** `KSC_SCHEMA_CONTRACT`
stays 26 and the marker's fields are unchanged, so no daemon or migration ordering applies.
`producer_version` in the manifest moves, which re-fingerprints and re-authorizes the half
exactly as any version bump does.

### Changed - 1.27.0: schema 26 -- shot hitgroup, per-shot rewind, and the sv_maxunlag in force

`KSC_SCHEMA_CONTRACT` 25 -> 26 (design: KTPInfrastructure
`docs/handover/SCHEMA_26_SHOT_HITGROUP_AND_REWIND.md`; its four open questions were ruled
yes on 2026-09-29).

- The shot row reads `dodx_get_shot_target3` (`target[22]`) and appends `hitgroup`, and,
  under the same `ksc_shot_detail_enabled()` gate but NOT the hitscan-firearm gate, reads
  `dodx_get_shot_rewind` and appends `rw_flags`, `rw_depth`, `rw_want`. Every cmd has a
  rewind, so misses carry it; analysis filters on `weapon_id`. `-1` when unpopulated.
- `trace_start_off` leaves the wire (0 on every stored sample), and `yaw`/`pitch` go through
  `ksc_shot_angle`, a +/-360 clamp, so the wire test can bound them at the `-999.00`
  sentinel. Worst-case shot line: 878 -> **906 B** against the 970 B ceiling, leaving room for
  the zero-spread counterfactual that takes schema 27.
- The manifest carries `(sv_maxunlag "%.3f")` after the revision pair, read once when the
  half is announced (the 10 s replay resends the same bytes).

⛔ **Deploy order: KTPHLStatsX migration 041, then the daemon that accepts schema 26, then
dodx with `dodx_get_shot_target3`/`dodx_get_shot_rewind` (the same nightly swap as this plugin
is fine), then this plugin.** A daemon that refuses 26 refuses the whole manifest and drops
every gated stream for the half. On an older dodx this plugin fails to load (unresolved
native), which is the intended loud failure. On an engine without `ktp_rewind_v1` the
`rw_*` fields are -1 and hitgroup still flows.

### Added - dodx: `dodx_get_shot_target3` and `dodx_get_shot_rewind` (schema 26, module side)

The module half of schema 26 (design: KTPInfrastructure
`docs/handover/SCHEMA_26_SHOT_HITGROUP_AND_REWIND.md`). Nothing calls either native until
stats_logging 1.27.0; that plugin needs this module, so the module must ship no later than it.

- **Hitgroup.** `KTPCaptureShotGeom` already wrote `ptr->iHitgroup` into the geometry stash,
  whose one destructive reader is the AC ledger. The target stash now carries it too
  (`tgtHitgroup`, stamped next to `tgtEntIndex` in the same first-wins window; -1 outside
  0-99). `dodx_get_shot_target3(id, weapon, target[22])` returns `target2`'s 21 cells in the
  same order plus `[21]` hitgroup. `dodx_get_shot_target2` is unchanged, for older plugins.
- **Rewind.** dodx resolves the engine's named plugin API `ktp_rewind_v1` through
  `RehldsFuncs_t::GetPluginApi` at attach, retrying at every server activate until it finds
  it. Every cmd's PreThink hook body, right after `cmdSeq++`, stamps the engine's open record
  into a new seq/consume pair (`rwSeq`, flags, depth, want). That body runs inside the
  packet's `SV_SetupMove`/`SV_RestoreMove` window, so the record is the rewind this cmd's
  traces ran against, and it is stamped for misses as well as hits. Reading at emit time
  instead would attribute the next packet's rewind; stamping at trace time would leave every
  miss without one. `dodx_get_shot_rewind(id, rw[3])` returns `{ flags, depth_ms, want_ms }`
  and 1 only for the calling cmd's own record; it is destructive, and -1/0 for a bot, an
  engine without the API, or another cmd. Depth and want are clamped to 0-9999 ms and flags
  to 7 bits at the stamp.
- **No `rehlds_api.h` change.** `GetPluginApi` is already in the bundled prefix copy, so the
  minimum `REHLDS_API_VERSION_MINOR` does not move and this module runs on the current engine
  with every rewind read reporting no record. `public/resdk/engine/ktp_rewind_api.h` is a byte
  mirror of the engine's; Header Drift now diffs it.
- Tests: `scripts/test_shot_rewind.cpp` (pairing, destructive read, no inheritance across a
  cmd with no record, clamps; run with a negative control in ci.yml) and two contract tests in
  `test_stats_life_boundaries.py` (`target3` is `target2` plus one cell, the stamp sits after
  `cmdSeq++` in PreThink and not at trace time).

### Fixed - 1.26.3: a round restart no longer logs a grenade throw for every player holding one

Once 1.26.2 made the AmmoX path run, a round restart started producing a
`KTP_GRENADE_THROW` for each live player who still held exactly one grenade. The
respawn strips the grenade through AmmoX, and that `1 -> 0` arrives before
`dod_client_spawn` forgets the counts, so the observer read it as a one-step
decrease on a live player, which is how it recognises a throw. The 0.5 s poll never
saw it: by the time it ran, spawn had already reset the counts.

Measured on the NY1 canary, 14 halves under 1.26.2 compared with 40 halves under
1.26.1 across the fleet (2026-09-29 to 2026-10-03):

- 1.26.2: 4,560 throws against 4,459 `tracked` bursts. 104 of the throws that have
  no burst carry the same `game_time`, to the hundredth, as their thrower's own
  spawn row inside a round-restart cluster.
- 1.26.1: 11,469 throws against 11,482 bursts, and none of that shape.
- With those 104 removed the canary is at 4,456 throws to 4,459 bursts (0.999),
  in line with 1.26.1 (0.999).

The fix: a throw is now held for one 0.1 s task tick before it is buffered, and
`dod_client_spawn` withdraws a held throw for that player. Position, angles,
`game_time`, `event_epoch` and the in-hand weapon id are still read in the throw
frame. Only the per-type sequence waits for the commit, so a withdrawn throw leaves
no sequence hole for gap repair to chase. Held throws are committed ahead of the
drain at every half close, at match start and at `plugin_end`, and on disconnect,
so a real throw always lands in its own half and is never handed to the slot's next
occupant.

This is **not** the stats pause. These rows looked like a pause leak because a round
restart ends every round freeze, but neither stream checks the pause: `tracked` comes
from Detonate's TraceLine, which dodx does not gate. Real throws made during a freeze
still detonate and are still tracked: on the canary, 34 throws made 5-10 s before
a restart have their burst. Gating throws on the pause would have dropped those and left their bursts
orphaned. A grenade thrown in the last few seconds before a restart still has no
burst, because the restart removes it before it can detonate. That is the
background rate, and it was there in 1.26.1 as well.

No wire or schema change. `KTP_GRENADE_THROW` keeps its fields and their order, and
`KSC_SCHEMA_CONTRACT` stays at 25, so the daemon needs no change and does not have to
go first. The only difference on the wire is that the restart-edge rows stop arriving.

### Fixed - dodx / stats_logging: `step_timer_fires` was documented as a control it cannot be

Every comment describing `step_timer_fires` called it an INDEPENDENT observation of the
same event as `steps_ground`, and "the only control -- read it before any per-player
footstep figure". Measured against 15,207 live `ktp_move_census` rows on 2026-09-30, it
is neither.

- It co-moves with the exposure under test: coefficient on ducked fraction **+4.02**
  [+3.72, +4.32], on duck-tap rate **+0.49** [+0.24, +0.76].
- Its row-level correlation with emitted steps per second is **r = 0.005**, so it is not
  tracking the event the comment said it observed.
- `steps_ground / step_timer_fires` is therefore a ratio whose denominator is the
  variable under test. It renders a clean, monotone "footstep suppression" of **-4% to
  -28%** across the duck range that is entirely the denominator moving -- and that was
  drafted as a finding before the co-movement was measured.

What resets `v.flTimeStepSound` across a duck transition is not readable from this tree:
DoD owns those constants and `pm_shared` is not in KTP-ReHLDS (only `pm_defs.h`). The
replacement comments therefore state the co-movement and stop, rather than theorising a
mechanism nobody here can check.

The hazard the old text named is real and now has no remedy in this stream: a server that
stopped emitting footsteps reads exactly like quiet players. A per-player footstep figure
has **no** control here, and saying so is the correction -- substituting this column is
what went wrong.

Comment-only. No behaviour change, no version bump, nothing rebuilt: the shipped dodx and
`stats_logging` artifacts are byte-unaffected and no wave is owed.

Sites corrected here: `modules/dod/dodx/KTPMoveAccum.h`, `modules/dod/dodx/NBase.cpp`,
`plugins/include/dodx.inc`, `plugins/dod/ktp_stats_capture.inc`, `CLAUDE.md`, and a pointer
on the 1.25.0 entry. The live `ktp_move_census.step_timer_fires` column COMMENT carries the
same claim from migration 038; that is fixed by a forward migration staged in the operator
queue, never by editing an applied migration. `KTPHLStatsX` carries its own copies.

### Fixed - dodx: a deferred score is sent ahead of the stats pause

`Client_ObjScore` accepts a score only while the module is active, then defers
`client_score` / `dod_score_event` by 0.25 s so the control point can be resolved
after `SetObj` arrives. Both PreThink paths did that send *after* their
`isModuleActive()` return. A round-winning capture starts the round freeze, and
KTPMatchHandler 0.10.176 is the first build that actually pauses dodx for a freeze
(its RoundState handler was dead before). When the freeze lands inside the 0.25 s
deferral, the send waited out the freeze, resolved its CP well past the 2 s window,
and the round-winning capture's `KTP_SCORE_EVENT` carried `flag_index -1`, with a
`game_time` and `round_time_left` from the end of the freeze rather than the capture.

- The send is now `DODX_SendPendingScore()`, called from both PreThink paths ahead
  of the pause gate (after the extension-mode ingame/Init handling). It is the only
  place `dod_score_event` is executed in `moduleconfig.cpp`.
- Which scores count is unchanged: a score arriving while paused is still refused at
  `Client_ObjScore`, and the match/half reset still drops a pending send.
- With no pause in the 0.25 s window, the forwards, their timing and the CP they
  carry are identical to before.
- `scripts/test_score_send_before_pause.py` pins the ordering, with `--selftest`.

### Fixed - 1.26.2: the AmmoX grenade-throw path is an event, so it actually runs

`ksc_msg_ammox` was registered with `register_message`, and in extension mode
`register_message` handlers are never dispatched: the native only appends to
`msgHooks[]`, which only the Metamod `C_MessageBegin`/`C_MessageEnd` path reads,
while the ReHLDS `IMessageManager` hook serves `register_event`, core and module
handlers only. Every `KTP_GRENADE_THROW` so far came from the 0.5 s ammo poll --
throw `game_time`s bunch inside one ~0.1 s window of the poll cycle. The core
defect is tracked as its own issue; this is only the plugin's way round it.

- AmmoX is now `register_event("AmmoX", "ksc_evt_ammox", "b")`, reading the ammo
  slot and count with `read_data(1)`/`read_data(2)`.
- The event and the poll still feed one observer with one last-seen count per
  channel. That count is written before anything can return, so whichever source
  sees the one-step decrease first emits and the other reads an unchanged count: a
  throw cannot be emitted twice.
- The in-hand check no longer rejects. It only supplies the exact weapon id; when
  the grenade is not in hand the id comes from the channel, as on the poll path.
  Before, a rejection on the AmmoX path had already recorded the new count, so the
  poll could not recover that throw -- harmless while the path was dead, a silent
  loss once it runs.

No wire or schema change: `KTP_GRENADE_THROW` carries the same fields and
`KSC_SCHEMA_CONTRACT` is unchanged, so no daemon has to go first. What changes is
when a throw is seen (the throw frame instead of up to 0.5 s later) and, when the
grenade is still in hand, `weapon_id` read from the hand rather than inferred from
the class.

### Changed - 1.26.1: schema 25 completed -- `round_time_left` on score rows, `shooter_flags` bit2 dropped

Schema 25 is the bundle ruled 2026-09-23, and it ships as one producer. 1.26.0
(#144) carried only the first item; no 1.26.0 build was ever deployed, so the
ordinal is completed here instead of being bumped to 26. The label moves to
1.26.1 because Lane B has already built and run #144's merge as `1.26.0`, and a
manifest reading `schema 25 / 1.26.0` must keep meaning "score rows have no
clock", or the version stops telling readers which rows can carry it.

- `KTP_SCORE_EVENT` gains `(round_time_left "%.1f")` from `dodx_get_round_time()`,
  placed before `game_time`. Same field name, source, units and sentinel as
  `KTP_OBJECTIVE_ATTEMPT` and `KTP_FLAG_STATE` (seconds; -1.0 when the half has no
  time limit). The daemon stores it in `ktp_score_events.round_time_left`
  (KTPHLStatsX migration 039); a score row from a schema 21-25 producer that lacks
  the field is stored NULL.
- `shooter_flags` on the shot wire is `target[16] & 0x3`: bit0 FL_ONGROUND and bit1
  FL_DUCKING stay, bit2 (IN_ATTACK2 held) goes. It was 0 on all 89,200 production
  shot rows carrying the field (bits 0 and 1 set on 88,234 and 38,260), and nothing
  in the daemon, analytics, AC or site reads it. The module still sets the bit, so
  `dodx_get_shot_target2` keeps its documented 21-cell layout; the mask is
  producer-side only and no dodx restage is needed.
- `shooter_punch_pitch` / `shooter_punch_yaw` left the shot wire in 1.26.0 (#144):
  0 on 33,176/33,176 human rows, because DoD recoil is not in `v.punchangle`.

Deploy order: migration 039, then the daemon that accepts schema 25 and writes the
column, then this plugin. A schema-25 manifest is refused by a daemon that only
knows 21-24, which drops every gated stream for the half, not just the new field.

### Added - 1.25.0: crouch-input and footstep-emission census (measure-only)

A second per-usercmd sensor beside the aim sampler, and a new dodx hook on the
engine's own sound path. It counts crouch button presses, the time a player spends
in each movement state, and the footsteps the server actually emitted for him.

**It applies no threshold, computes no ratio and reaches no conclusion, and that is
a contract rather than a phase.** There is no calibrated positive class for what
this measures, so any cut-point chosen now would be a guess wearing the authority of
a measurement -- and this repository is public, so it would be a published one. The
producer ships distributions, not judgements: time is a histogram over horizontal
speed rather than "time above a threshold", precisely because the threshold is the
whole question.

**Both halves ship in one marker and one native, deliberately.** A footstep count
read without the crouch census beside it describes an ordinary crouch-walker exactly
as well as it describes anything else; keeping them inseparable at the source is
cheaper than remembering the rule downstream.

`KTPMoveAccum.h` / `KTPSampleMove` rest on an engine ordering worth stating: inside
one `SV_RunCmd` the engine assigns `v.button` from this command *before*
`SV_PlayerRunPreThink`, and writes `v.oldbuttons` only *after* the pmove phase. At
the sample point `v.button & ~v.oldbuttons` is therefore a true rising edge with no
state of our own to keep. Velocity, flags and `fuser4` are pmove write-backs, so
they describe the state the command acts on, not the one it produces -- a tap's
recorded stamina is the stamina the tap was applied to.

`step_timer_fires` is the control and is not decoration. It watches the engine's own
`v.flTimeStepSound` reset -- an independent sensor for the same event as the counted
sounds. Timer fires with no steps means the *server* stopped emitting footsteps
(`mp_footsteps`, or a step path that no longer reaches the sound hook). Without it
that is indistinguishable from every player moving silently, and the second is the
reading that would be believed.

🔻 **CORRECTED -- see the `step_timer_fires` entry above.** It co-moves
with duck actuation and cannot serve as a control. The paragraph above is what shipped,
not what holds.

### Added - 1.25.0: dodx registers the ReHLDS `SV_StartSound` chain

ReAPI already exposes this chain to Pawn as `RH_SV_StartSound`, but that dispatches
a forward for *every* sound the server emits -- every shot, every voice line, every
ambient. dodx registers the same underlying chain and rejects all of them with one
integer compare, never entering the VM.

That compare is `recipients == 1`, and it is structural rather than a guess from the
sample name: the engine's `PM_SV_PlaySound` is the only caller that passes 1 -- every
other `SV_StartSound` site, and `PF_EmitSound` behind every plugin and game-DLL
sound, passes 0. It also happens to be the flag that makes the engine skip the
emitter when it multicasts (the client predicts its own footsteps), so what is
counted is exactly what the *other* players were sent.

### Added - 1.25.0: `move_census` producer stream, on a capability not a schema

`ksc_move_flush_task` emits one marker per window for each player who moved, into
the existing async ring.

**`KSC_SCHEMA_CONTRACT` is deliberately NOT bumped.** A stream is gated by its
capability bit, not by the schema ordinal -- the daemon authorizes on `schema >= 23`
**and** the per-event bit -- and the daemon's capability list is a minimum rather
than an exact set, so an extra name validates against a receiver that has never
heard of the stream.

That turns the deploy hazard from fatal into local. An unknown *schema* gets a
producer's whole manifest refused, taking every other capture stream down with it
for that half; an unknown *capability* loses only the stream the daemon cannot
read. It also leaves the next ordinal free for the bump already ruled against it.
Deploy the daemon first regardless.

New natives: `dodx_get_move_stats`, `dodx_get_move_hist`, `dodx_get_move_geom`,
`dodx_reset_move_stats`. `dodx_get_move_hist` bounds its write by the caller's own
array and returns the cells written, so a module that outgrows a consumer's budget
truncates visibly instead of overflowing it -- the hazard `AIM_KEEP_WINDOWS` handles
by hand. `dodx_get_move_geom` exists so a stored row keeps its meaning: without the
bucket geometry on the wire, changing it later would silently reinterpret every row
already written.

### Added - 1.24.5: life boundaries say whether the round was actually running

`ktp_life_events.round_live` has existed since the table did, documented as
"reserved: NULL=unobservable in v1; future authoritative 1=live/0=paused". It
is NULL in all 384,840 rows -- nothing ever wrote it. The daemon has always
been ready for it: it reads `round_live` off the marker, validates `^[01]$`,
and writes the column or NULL. Only the producer was silent.

This matters because **the scoreboard zeroes at the round RESTART, not at the
live command**, and DoD puts several seconds between them. Everything killed
or captured in that gap belongs to nobody's scoreboard. On one reviewed match
it was four deaths, two kills and two flag captures -- including a "35 kills
on the screenshot vs 37 in the database" that had been filed as a suspected
misread cell and was really two bayonet kills six seconds before the restart.
Across production: 422 frag rows in 203 matches.

`ksc_round_live_now()` needs no new hook. The DODX clock projects from
`m_flRestartRoundTime` the moment a clan restart is scheduled, so it reads
above `mp_timelimit` for exactly the countdown and drops back under it when
the round starts -- the same signal `ksc_break_observe_round_clock()` already
uses for cap-break suppression, asked without touching its latch. It is read
at emit time rather than latched on the 0.5 s poll, because the restart's own
spawn burst is the first event of the live round and a latch can still be
reporting the countdown when those spawns fire.

Returns -1, emitted as an empty value and stored as NULL, when the question
is unanswerable: no clock, or `mp_timelimit 0` (a legitimate setting with no
half clock to compare against). An honest NULL is the difference between "not
live" and "not knowable"; a 0 would read as a paused round that never
happened.

No `KSC_SCHEMA_CONTRACT` bump and no daemon change: `getProperties()` parses
marker properties by key, not by position, so an added key is accepted by the
daemon already deployed, and the column is already on production.

### Fixed - 1.24.5: the life buffer counts its truncations

`KSC_LIFE_BUF_LINE_LEN` rises 416 -> 512. The worst-case `life_boundary`
line -- a 95-char player string, a 63-char match id and every numeric field
at full signed width -- is **493 characters with `round_live` and was already
476 without it**. `copy()` drops the overflow silently, and what it drops
first is the trailing `(sequence ...)` the daemon places the marker by.

Two guards were missing, which is why nobody knew. The shared buffer has
counted truncations since it was written; this one never did, so the only
symptom was a marker the daemon's regex quietly stopped matching. And the
contract test that exists to catch exactly this built its worst-case line
only as far as `(slot ...)` -- 363 characters -- so it compared a third of
the line against the limit and passed. It now builds the whole line, and the
buffer counts and logs its truncations the way the shared one does.

### Fixed - 1.24.4: the manifest is re-logged every 10 s while a half is live

The manifest is one UDP line sent once at activation. Lose that packet and
the daemon never allocates the half's state: every authorized stream
(`shot`, `objective_attempt`, `grenade_entity`, `position`,
`team_membership`) is dropped for the whole half and the rest go
unobserved -- `daemon_received = 0` on every health row while the health
rows themselves arrive. Two of ~150 S10 halves so far (`1789589746-NY2`
h1, `1.3-6848-NY1` h2), and together they are almost all of the fleet's
remaining "lost" markers. Gap repair cannot help: with no state there is no
gap to see.

The exact emitted line (same sequence, same epoch) is kept and re-logged
every other flush while the producer context is confirmed, never after
close. The daemon's fingerprint + upsert make a byte-identical replay a
no-op; once a late replay is accepted, gap repair (cap raised to 256 in
KTPHLStatsX#119) pulls the interim markers back from the retention ring.
Cost: one ~600 B line per 10 s per server.

### Fixed - 1.24.3: duel accumulation reads deltas, not lives

1.24.1's per-life fold assumed the module clears `victims[]` every life.
It does -- for humans: the reset is armed by ResetHUD (`usermsg.cpp:65`),
which fake clients never receive, so a bot's record is session-scoped.
Lane B 35393677016 (all bots) summed 305 kills from 53 frags by re-adding
the running total at every death. Also, `get_user_vstats` returns 0 and
writes nothing for a pair with no hits, which the reader ignored.

Now each pair keeps the last value read; a sample adds only the movement
since it, and a counter that went down means the module reset in between,
so the new value is the movement. Half start takes the baseline from the
module's current values, so a bot's warmup carry-over is not counted. Same
read points as before (attacker's life end, flush); reading twice adds
nothing. Correct for humans, bots, and a human who reconnects. The spawn is
also a read point: a round restart respawns survivors with no life end,
and the module clears their record 0.25 s later -- Lane B 35396419360 lost
11 of 64 kills that way. A disconnect samples before it forgets.

### Fixed - 1.24.2: 1.24.1's flag-position retry task shared the shot-flush task id

`KSC_TASK_FLAG_POSITIONS_RETRY` was defined as 88014, which is
`KSC_TASK_SHOT_FLUSH`; the `remove_task` before arming the retry killed the
1 s shot flush, and Lane B run 35391598159 drained a 553-shot ring at match
close with 41 dropped. 1.24.1 was never staged. The retry id is 88015 and a
contract test now rejects any duplicate `KSC_TASK_*` value.

### Fixed - 1.24.1: three module-semantics misreads found on the first human half

`1.3-6845-NY1`, 2026-09-18, the first 1.23.1 match with people in it. Every
stream reconciled exactly (including 271/271 grenade throws); the values in
three of them were wrong.

- **Duel matrix was one life per player.** dodx clears `victims[]` in
  `restartStats(false)` -- the per-LIFE reset -- so `get_user_vstats` is this
  life only, not the session the plan assumed; the half-close read produced 12
  rows with one death each. Each life is now folded into a per-half
  accumulator when it ends (the plugin already owns that boundary) and the
  flush adds the live life once; a life taken at death is never read again.
  Also on the wire: dodx's `deaths` slot on the attacker's record means "this
  victim died to me", so `kills` is now that value; the module never writes
  its `kills` or per-victim `shots` slots, so those columns are 0 by
  construction.
- **Cap progress was always 0.** `CA_timetocap` is `m_nCapTime`, an int cell
  (unlike `CA_time_remaining`, returned through `amx_ftoc`); a `Float:` cast
  read the integer's bits as a float. `float()` now; attempt rows and the
  flag-position metadata both get real seconds.
- **`identity_resolved` was a pre-resolve snapshot.** The module resolves
  control-point identity ~2 s after map load and re-fires
  `controlpoints_init` only if that changes the order, so 888 of 1008 fleet
  rows read 0. When unresolved at emit, the flag positions are re-upserted
  once 6 s later.

### Added - capture gap repair: retention ring + `ktp_capture_resend` (1.24.0)

Every data line now leaves through `ksc_log_retain`, which also keeps it in a
256-entry ring keyed by (stream, producer sequence). When the daemon sees a
hole in a stream's sequence it sends `ktp_capture_resend <stream> <seq,...>`
over rcon and the line is logged again with `(resent "1")` appended; the
daemon admits it only while that sequence is still missing. Closes the
~0.1% transit loss measured on the fleet. Untracked sentinels (sequence 0)
are not retained. Cost: one strfind per emitted line and ~1 MB of plugin
data; the command is rcon-only.

### Fixed - 1.23.2: stats_logging was invisible to amx_ktp_versions

The plugin called `register_plugin` but never `KTP_RegisterVersion`, so it did
not appear in `amx_ktp_versions` -- measured after the 1.23.1 activation on
2026-09-18, that command returned exactly 9 plugins on all 24 instances and
`stats_logging` was not among them.

The consequence was that `ktp-verify-deploy --check-runtime` reported GREEN 24/24
for a wave whose only artifact it could not see. That GREEN was sound for the
file-hash comparison and for the other nine plugins, and could not have failed
for this one. The evidence the plugin was running had to come from `[KTP-STATS]`
lines in the AMXX log instead.

The version bump is the point of this entry, not a formality. #132 changed the
source without it, so a build of main would have shipped a different artifact
under the label 1.23.1 -- the label live on 24 instances and pinned to a review.
Two builds sharing a version string is the drift this estate identifies by md5
precisely because labels cannot be trusted.

Adding the reporter bakes no build timestamp: this repo's `plugins/compile.sh`
generates no `build_info.inc`, and `ktp_version_reporter` `#tryinclude`s it with
an `"unknown"` fallback, so the plugin stays byte-reproducible.

### Fixed - 1.23.1: duel rows and grenade throws never emitted (first full Lane B)

Lane B run 35213729357 -- the first full bot match on the merged 1.23.0 --
carried `score` (33/33) and `player_state` (165/165) cleanly and produced zero
`duel` and zero `grenade_throw` markers.

- **Duel:** KTPMatchHandler flushes (`dod_stats_flush` per player) and then
  CLEARS the module's per-player counters before `KTP_MATCH_END` and before
  `ktp_half_end`, so the delta taken at half close read zero. Each attacker's
  rows are now emitted from its own `dod_stats_flush`, once; the close only
  covers players that were not flushed (a disconnect race), never both.
- **Grenade throw:** the engine never sends `AmmoX` to fake clients, so an
  all-bot lane cannot produce the edge. A 0.5 s poll of `dodx_get_grenade_ammo`
  on the existing zone task now feeds the same observer; AmmoX keeps frame
  precision for humans, the poll catches everyone else, and whichever source
  sees the one-step decrease first wins -- the other sees an unchanged count.
  Poll-sourced throws carry up to 0.5 s of timestamp slack and do not
  require the grenade in hand (the switch-back has already happened);
  weapon id comes from the ammo channel, mills_bomb for British classes.
  Lane B cannot exercise this stream at all: new_bot bots carry zero
  grenade ammo (244/244 poll observations across 12 bots read 0) and spawn
  their grenades directly, so bursts appear with no throw. `grenade_throw`
  is verified on the first human match, not in the lane.

### Added - grenade throw stream (1.23.0)

`KTP_GRENADE_THROW`: the throw, with the thrower's position and view angles,
declared as `grenade_throw` in `KSC_CAPABILITIES` with its own per-type
sequence and health row. The burst was never missing -- the lifecycle
tracker's `tracked` row fires from `CGrenade::Detonate`'s own TraceLine, and
production shows `tracked -> removed` 0.00 s apart on 27,827 of 27,830 S10
lifecycles -- so this is the half that makes cook time and throw-spot
geometry answerable.

Nothing in the module fires at the throw: `dod_client_weapon_fire` for a
grenade also runs from the Detonate trace, and `CurWeapon` never decrements a
grenade clip. The throw is read off `AmmoX`: the grenade ammo channel (9
hand/Mills, 11 stick) dropping by exactly one while a grenade of that family is
in hand and the player is alive. Spawn and disconnect forget the last count
so a class change or ammo reset cannot read as a throw. EX (thrown-back)
grenades are recorded with their own weapon id and type.

Daemon: KTPHLStatsX migration 034 / 0.3.21. A daemon without it drops the
markers.

### Added - expansion wave 2: score, duel and player_state streams (1.22.0)

Three low-volume streams, each declared in `KSC_CAPABILITIES`, sequenced from
its own per-type counter, and given its own capture-health row. Schema
contract stays 24; a daemon without migration 033 drops the markers and
nothing else changes.

- `KTP_SCORE_EVENT` (§3.2) from `dod_score_event`: the engine's own score
  attribution per player. `cp_index` is DLL index space; it becomes
  `flag_index` only when `dodx_cp_identity_resolved()` says DLL order equals
  dodx order, otherwise `flag_index` is -1 and `dll_index` keeps the raw value.
  No remap table, ever.
- `KTP_DUEL` (§3.5): the per-(attacker, victim) `get_user_vstats` matrix the
  module already keeps, snapshotted when the producer context activates and
  emitted as a delta at half close, before that half's health row. Direct
  `log_message` (up to 132 lines at an idle moment; the shared ring is
  smaller), with the health counters kept by hand. The base is invalidated
  after emission so an overtime double-close cannot re-emit, and a slot's
  base is cleared on disconnect because the module's counters restart with
  the slot.
- `KTP_PLAYER_STATE` (§3.7): `prone`/`unprone` from `dod_client_prone`;
  `deploy`/`undeploy` edges from `dodx_is_deployed` on the existing 0.5 s poll,
  bipod classes only (BAR, 30cal, FG42, MG34, MG42, Bren). `dodx_is_deployed`
  had no caller before this; the class gate keeps any offset garbage off the
  wire for everyone else.

Not taken: §3.3 detonations -- because they are already captured. The
TraceLine that fires `dod_grenade_explosion` and starts the entity tracker is
`CGrenade::Detonate`'s own downward trace: production shows `tracked` ->
`removed` 0.00 s apart on 27,827 of 27,830 S10 lifecycles. `tracked` IS the
burst (position = the trace end just under the grenade). An `exploded` kind
would duplicate it. What does not exist is the throw -- cook time needs a
throw marker, which is a separate, small stream.

(Correction 2026-09-16: an earlier version of this entry said the forward
fires on the throw. It does not.)

### Added - contract tests for stream declaration and per-type sequencing

Two source-level tests in `scripts/test_stats_life_boundaries.py`, each pinning
a contract that a shipped build once broke:

- Every entry in `g_kscEventNames` (the streams whose health rows are emitted)
  is declared in `KSC_CAPABILITIES`, and the names line up with the
  `KSC_EVENT_*` enum by index. 1.19.3 emitted `shot` without declaring it and
  every match report on that build failed. `frag` / `frag_context` is the one
  daemon-side alias and is spelled out in the test.
- No data stream takes its sequence from the shared `g_kscSequence`: the only
  callers of `ksc_next_sequence()` are the manifest and health emitters, the
  only readers of the counter are those plus its reset, and every stream has
  a `ksc_next_type_sequence(KSC_EVENT_<own type>)` call. Position and shot each
  independently fed the shared counter and broke per-type gap accounting.

No producer change; `stats_logging` is unchanged.

### Added - expansion wave 1: additive fields on existing streams

`ktp_stats_capture.inc`, `stats_logging.sma` 1.20.5 -> 1.21.0. No new stream,
no schema bump: same precedent as migrations 029-031, which widened the shot
row at schema 24. Pairs with KTPHLStatsX migration 032.
Design: `ENGINE_STATS_EXPANSION_PLAN_20260909.md` §3.1/3.4/3.6a/3.8/3.9/3.10.

- **Objective attempts** carry `progress` (% of `CA_timetocap` elapsed; `-1`
  when the point has no capture area, never `0`), `peak_progress` (highest
  reading during the attempt, tracked on the 0.5 s poll), `timetocap`, and
  `round_time_left`. "Broken at 73 %" is now a column, not an inference.
- **Damage** carries `health_before`, `health_after`, `damage_applied`
  (health actually removed, clamped to `damage`). Per-victim health is seeded
  from `get_user_health` at life start and updated after every hit.
- **Life boundaries** carry `shots`, `shots_hitscan`, `first_shot_delay`
  (seconds from spawn to first shot, `-1` if none). Counted in
  `dod_client_weapon_fire` before the shot-stream cvar gate: they are life
  stats and do not depend on the shot stream being on.
- **Frag context** carries `k_yaw`/`k_pitch`/`v_yaw`/`v_pitch` (`-999` when
  unreadable). `KSC_BUF_LINE_LEN` 832 -> 1024 for the wider line.
- **Flag state** carries `round_time_left`; **flag position** carries
  `default_owner`, `points_for_cap`, `team_points`, `timetocap`,
  `identity_resolved` -- the map's authored values from the module, which is
  what the spawn-ownership table now reads from BSPs.

Skipped from the plan, deliberately: burst counters on life rows, `CP_pointvalue`
(reads 0 on every CP), `CP_can_touch`, `score_tick_in`, angles at attempt start,
movetype at death, grenade-tracker occupancy (needs a module gauge). Add when
a consumer asks.

Verified: amxxpc 2.7.33.5799 exit 0 against main's include tree; 43/43
contract tests (`test_wave1_additive_fields` added).


### Added - dodx logs the resolved grenade slots once per map

`[DODX] grenade slots map=<map> pdata_offset=<n> w13=<slot>(<source>) w14=<slot>(<source>)`, written
to the AMXX log alongside the existing slot-drift warnings. Each weapon reads `source=weaponlist`,
`source=pickup` or `fallback`. It is written once per map: as soon as both grenade slots have been
observed (normally on the first client's `WeaponList`), otherwise when the next map activates. A map
still unresolved at server shutdown logs nothing.

Why: for a real grenade the registry falls back to 9/11, so a map where `WeaponList` observed 9/11
and a map where nothing was observed returned the same slot, and the drift tripwire was silent on
both. Six days of fleet logs with zero drift warnings could not tell the two apart. This line can,
and issue #15 closes once it has run on the pool maps.

Also `grenade_slot_strict = 1` in `dodx.ini`, default off with behaviour unchanged: an unobserved
grenade slot resolves to -1 instead of 9/11, so the "could not resolve" return of
`dodx_get_grenade_ammo_index` and `dodx_get_grenade_ammo` becomes reachable. That case logs once per
map rather than per call. `scripts/test_grenade_slot_log.py` covers the source contract in CI.

### Fixed - dodx 2.7.35: reset `savedScore` on match/half restart

`CPlayer::restartStats(true)` (the KTP reset-all native, called at every match and half
boundary) cleared weapon/round/life stats but never touched `savedScore`, the module's
cached copy of the engine's last `ObjScore` value. The engine's own objective score also
resets to 0 at this boundary, so the next `ObjScore` message computed its delta against
the stale nonzero value: `lastScore = 0 - savedScore`, a negative number booked onto
whatever weapon the player held, silently subtracting warmup (or prior-half) objective
points from the new half's total.

Found 2026-09-13 auditing S10 day-1 production data: fitting each capture flag's point
value from `score` vs `ktp_flag_captures` counts across 312 player-halves showed 44
(14%) scoring 1-2 points below their capture credit, and 30 of those 44 had capped
during warmup. Caps themselves were never wrong -- only the derived objective-score
total. See `dod-objective-score-semantics` analytics memory for the full fit.

Reset `savedScore`, `lastScore`, `lastScoreCP` and `sendScore` alongside the existing
`all`-branch resets, matching what `Init()` already does for a fresh connection.

### Docs - `dodx_get_shot_geom` out[5] does not identify penetration shots (comments only)

The contract said out[5] (trace start offset) is near 0 for a normal shot and large on a
wall-penetration continuation. Production says otherwise: every geometry sample the AC table has
stored reads 0, and the value is carried to that column without loss. DoD's continuation traces
never reach the capture, so only eye-origin traces are measured. `dodx.inc`, `KTPShotGeom.h` and
the capture site now say so, including `tgtStartOff` on the shot-detail stash. No code change, no
rebuild needed.

### Added - stats_logging 1.20.5, the shooter's stance and movement at trace time

`dodx_get_shot_target`'s output array grows 16 -> 21 cells: `shooterFlags`
(FL_ONGROUND/FL_DUCKING/IN_ATTACK2, packed the same way `traceFlags` already
is), `v.punchangle` pitch/yaw x100, `|v.velocity|`, and `v.fuser4` (DoD's
stamina gauge). All sampled at the same trace-time instant as the existing
target-state group, off the SHOOTER's own edict.

Why: `errUdeg` already reports how far a shot's resolved angle missed by, not
why. DoD's own accuracy model penalizes movement, ducking/hip-fire, and
unsettled recoil, and none of that has ever been recorded per shot -- so a
wide miss from a sprinting or hip-firing shooter reads identically to one
from a stationary, deployed shooter without it. Same gate as the rest of this
stack: `ktp_stats_shot_detail`, default off, 12-mans only.

`KSC_SHOT_BUF_LINE_LEN` 896 -> 1152 for the 5 new wire fields -- measured
worst case 1039B via `test_shot_wire_line_fits_shot_buffer`, which derives
the bound from the live format string rather than a transcribed one.

### Added - stats_logging 1.20.4, per-shot registration diagnostics (dodx 2.7.33)

`dodx_get_shot_target`, a new DODX native, plus the `SV_EstablishTimeBase`
hookchain (declared in `rehlds_api.h` and never previously registered).
Together they capture, at the instant a weapon trace resolves: the target's
health/deadflag/team, the shooter's team, the shooter's ping and loss, the
number of traces in that usercmd (player-hitting and total), the trace
fraction, flags for `fStartSolid`/`fAllSolid`/target `SOLID_NOT`/target
`DAMAGE_NO`, the trace's start offset from the shooter's eye, and the client's
`lerp_msec` and dropped-command count.

Stashed independently of `dodx_get_shot_geom`, whose destructive single-consumer
contract with KTPMatchHandler is unchanged byte for byte -- a second consumer
sharing that stash would have starved whichever read second, and widening its
`out[]` would have overflowed the caller's fixed `geom[6]`.

Why: ~24% of shots the server's own lag-compensated trace confirmed struck a
hitbox produce a matching damage row, fleet-wide and uniform across all 14
endpoints. These columns separate the explanations (already dead / teammate /
not damageable / trace started in solid) from the genuinely unexplained. A bot
lane measured `fStartSolid` at a 0.0% damage rate against 79.0% for clean
traces -- 87 eye-origin traces that produced no damage between them.

Gated by `ktp_stats_shot_detail`, default **0**: the diagnostics cost a native
call per actuation and ~230B of wire. KTPMatchHandler raises it per match type
(`ktp_shot_detail_types`, default 12-mans only). The read is restricted to
hitscan firearms, per the native's contract -- melee genuinely populates the
stash, so an ungated read mixes knife swings into a bullet-registration
population.

`KSC_SHOT_BUF_LINE_LEN` 640 -> 896 for the widened line (worst case measured at
817B; a Pawn string is one 4-byte cell per character, so the ring costs
ENTRIES * LINE_LEN * 4). `KSC_SHOT_BUF_MAX_ENTRIES` stays 512, which was sized
against the documented ~120 shots/s burst.

### Added - the shot target's identity, and a measured wire budget

The native already returned the target's ENTINDEX as `out[0]`; the producer
read `out[1]` onward and threw it away. That discarded the one field that makes
an exact shot-to-damage join possible, leaving correlation to (attacker, time),
which cannot tell a shot that hit its target from one that registered nothing
while an unrelated shot by the same player landed on somebody else.

Sent as the engine userid rather than the raw entindex -- same wire cost, but an
entindex is a slot number reused after a disconnect, so it identifies a player
only within a life. For players the entity index and the AMXX player index are
the same value, so this needs nothing new from the native.

`test_shot_wire_line_fits_shot_buffer` derives the worst case from the live
format string instead of transcribing it, so adding a field re-measures the
bound rather than leaving a stale literal behind. This stream has overflowed
twice from reasoning about the length instead of measuring it, and once had its
buffer raised against an overflow that re-measurement showed never happened.
Worst case is now 880 bytes against the 896 cap, with every numeric at INT_MIN
width -- a bound that cannot actually co-occur, so it is provable, not assumed.

### Fixed - the per-type sequence space is scoped to (match, half), not to context activation

`ksc_reset_health()` zeroed `g_kscTypeSequence[]` on every producer-context
activation, and a context can re-activate inside a half -- any DODX match-id
mismatch closes and re-opens it. Sequences then restarted at 1 partway through
a half that already had a shot 1.

That was survivable while duplicates were merely visible. It is not survivable
alongside HLStatsX migration 028, which makes
`(server_id, match_id, half, producer_sequence)` UNIQUE and turns the insert
into `ON DUPLICATE KEY UPDATE id=id` so a retried batch is a no-op: a restarted
sequence makes every genuinely new shot after the restart collide with a real
earlier row and be swallowed as a retry. The dedup guard would have converted a
visible duplicate into silent loss, which is strictly worse.

The health counters still reset per activation -- that is per-activation
accounting and should. The sequence space now resets only when the producer's
`(matchid, half)` actually changes, which is the same scope the daemon keys its
gap tracking by.

### Fixed - the shot ring is drained at capture-context close

`ksc_shot_flush()` is split out of the 1s timer task so a closing context can
force it, and `ksc_close_producer_context` drains it before emitting health.
Previously a context closing between ticks left shots in the ring, which were
then emitted after `ksc_emit_health` had taken its counters and after the
match's end marker: correctly attributed, but unreconcilable against the health
row.

### Fixed - `dod_client_weapon_fire` documentation

The contract claimed it never fires for bots. `saveShot()` gates on
`ignoreBots()`, which only skips bots when bot *ranking* is disabled; a 12-bot
lane run produced 595 markers. Also records that only a clip decrement of
exactly 1 (or 2 for MG42) counts as a shot, so the stream is a lossy
denominator rather than a complete actuation count -- which matters because
accuracy is computed against it.

### Fixed - stats_logging 1.19.3, schema 23 pin for the fleet release line

`ktp_stats_capture.inc`, `stats_logging.sma` 1.20.x -> 1.19.3. Ships #104's
flag-ownership fix (already on `main`) against schema 23, which is what the
deployed daemon actually authorizes. `main` carries schema 24 for forward
work (the `shot` capability); this line stays at 23 until the deployed
daemon is upgraded to accept it. `KSC_CAPABILITIES` drops `"shot"` to match.

### Fixed - the shipped stats plugin did not compile

`ktp_stats_capture.inc` called `dod_is_deployed(id)` on the shot row.
That is a **dodfun** native; this plugin includes `<amxmodx>` and `<dodx>`
and does not depend on dodfun, so merged `main` failed to build:

```
ktp_stats_capture.inc(2254) : error 017: undefined symbol "dod_is_deployed"
```

Nothing caught it. KTPAMXX CI skips plugin compilation by design, and
KTPInfrastructure's plugin build swallowed the compiler's exit status, so a
failed compile produced a SUCCESSFUL image that simply lacked
`stats_logging.amxx` -- and a server with no stats_logging collects nothing at
all, silently. Found by running the real `amxxpc` against merged main.

The field is removed rather than repaired. Both repairs were worse: adding
`#include <dodfun>` makes stats collection fail to load anywhere that module
isn't present, and deriving it from `dod_get_pronestate() == 2` catches only
PRONE deploys and silently misses standing or crouched ones -- a mislabelled
field rather than an absent one. `prone` already carries 0/1/2 from dodx's own
native, whose contract defines 2 as prone with the weapon deployed, so the
prone-deploy case is still on the row. Full deploy state wants a dodx
accessor; see ENGINE_STATS_EXPANSION_PLAN §3.7.

PLUGIN_VERSION 1.20.1 -> 1.20.2. Verified with amxxpc 2.7.33.5799: exit 0,
artifact produced.


**These entries are now part of the 2.7.32 re-cut below-the-line, not of 2.7.31.**
The `main` fixes and the 2.7.31 cut were developed in parallel and neither shipped
with the other; merging them changes the compiled module, so 2.7.31's pinned md5
no longer describes this tree. See the 2.7.32 note.

### Fixed
- **Flags a map authors as owned at spawn were recorded as neutral for entire
  matches** (`ktp_stats_capture.inc`, `stats_logging.sma` 1.20.0 -> 1.20.1).
  `ksc_read_owner` read only `CP_owner`, which carries the engine's *current
  holder* (`m_iTeam`) — 0 for any control point no team has taken since the
  last reset. The map's authored owner lives in `m_iDefaultOwner`, exposed
  separately as `CP_default_owner`. A home flag that opens owned and is never
  contested therefore read neutral for the whole match while the game itself
  rendered it owned.

  Measured on `dod_armory_b6`, match `1.3-6770-NY1` (NY SCRIM 1, 2026-09-09) —
  the first home-flag map played after the #97/#99 rollout, on a server
  carrying both the current plugin and a 2.7.32+ module:

  ```
  baseline half 1 @ gt=261.01   Allied First=0  Axis First=0
  baseline half 2 @ gt=77.00    Allied First=0  Axis First=0
  ```

  Neither flag appears in a single transition row for the whole match — they
  were never captured, so nothing ever corrected the reading. The map's own
  BSP authors `point_default_owner=1` on Allied First and `=2` on Axis First
  (verified by dumping the shipped `.bsp`), and dodx's `cp_index` order matches
  the plugin's exactly, so this was neither a map-authoring gap nor an
  index-space mismatch. The same blind spot is visible in `KTPHudObserver`,
  which reads `CP_owner` the same way.

  `ksc_read_owner` now resolves the two: `CP_owner` wins whenever it names a
  real team and **latches** so it keeps winning, including a later legitimate
  drop back to neutral — a real state a contested flag reaches
  (`dod_armory_b6`'s Warehouse does exactly that at `gt=1139.56`). Only a flag
  the engine has never reported a holder for falls back to `CP_default_owner`,
  which is precisely the case `CP_owner` cannot express.

  The latch and the cached defaults are refreshed at both points an ownership
  baseline is armed — `controlpoints_init` and `ksc_ensure_ownership_baseline`
  — and always *before* the first `ksc_read_owner` of that map or half. That
  ordering is load-bearing: the round-restart cascade hands a captured flag
  back to its authored owner between halves, and a latch left set from the
  previous half would report that restored flag as neutral for the whole of
  the next one.

  Degrades safely in both directions it can be wrong: a genuinely neutral map
  has `CP_default_owner == 0` on every flag, and a module older than the BSP
  default-owner seed (#9) reports 0 for every flag — both turn the fallback
  into a no-op rather than a guess. Plugin-only; no module change, no ABI
  impact, no schema change.

  `scripts/test_stats_life_boundaries.py::test_flag_owner_resolves_against_the_authored_default`
  locks the precedence, the latch, the both-conditions gate, and the
  refresh-before-read ordering at both baseline sites.

### Added
- **`dodx_is_deployed(id)` native** (`dodx` `NBase.cpp`/`CMisc.h`/`dodx.inc`).
  Module-side only: nothing calls it yet. It exists because the `deployed`
  field it was written for was removed rather than repaired (see *the shipped
  stats plugin did not compile*, above), and that entry names what is missing:
  *"Full deploy state wants a dodx accessor"*. This is that accessor.
  `dod_get_pronestate` cannot substitute -- its `2` is *prone* with the weapon
  deployed, so a standing or crouched deploy on a rest reads 0.
  `dod_is_deployed` cannot be used either: it is a **dodfun** native, and the
  fleet loads exactly `amxxcurl`, `reapi`, `dodx` (Tier-2 runner
  `modules.ini`), so an `#include <dodfun>` compiles green and then fails at
  load time on every server -- a loud build error traded for a silent
  fleet-wide collection outage.
  Straight port of dodfun's `is_weapon_deployed`: same pdata read
  (`STEAM_PDOFFSET_WDEPLOY`, `230 + LINUXOFFSET`), same `== 1` test, same
  validity guard `dodx_set_user_class` already uses. Named `dodx_` so it
  cannot collide with dodfun's registration if that module is ever loaded
  alongside.
  **The offset is inherited, not measured on this fleet.** dodfun is on 0 of 5
  hosts, so `230 + LINUXOFFSET` has never been exercised against the DoD build
  the fleet runs. A wrong offset here reads a neighbouring int and reports a
  plausible 0/1 -- it does not crash. That risk is dormant while the native has
  no callers; **validate the offset before wiring a call site**, not after.
  Re-adding a `deployed` field is therefore a three-part change for later, not
  part of this one: this native + the column back in `migrate_027` + the call
  site, with the `dodx 2.7.33+` plugin floor called out at that point.
- **Shot-context stream: shooter position and facing on every weapon actuation**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.19.1 -> 1.20.0, schema 23 ->
  24). Implements `dod_client_weapon_fire`, which fires on every shot
  (`CMisc.cpp` `saveShot()`) but which no collection plugin previously
  consumed. Does not duplicate KTPMatchHandler's existing per-shot ledger
  (`ktp_ac_weapon_fires`, aim geometry included) -- it emits the one thing
  that ledger cannot: where the shooter was standing and facing at the
  moment of the shot (`position`, `yaw`, `pitch`, `prone`, `deployed`).
  Intended join to the AC row is by player identity + weapon + nearest
  `game_time`/`event_epoch`, the same technique already proven on
  `frag_context`.
  - Own ring buffer (`KSC_SHOT_BUF_MAX_ENTRIES` 512 x `KSC_SHOT_BUF_LINE_LEN`
    640) and own 1s flush task, entirely independent of the shared
    damage/break/frag_context buffer -- measured production shot rate
    (~2,500/match, bursting to ~120/s in a fight) is an order of magnitude
    above what that buffer is sized for, and a burst must never evict a
    damage or break line.
  - New cvar `ktp_stats_shots` (default 1) as an operational kill switch,
    independent of `ktp_stats_capture`.
  - No shot detection of its own -- reads state off the forward's own
    dispatch only, per `CMisc.cpp:470-472`'s prohibition on a second
    detector running alongside the module's clip-decrement path.
  - No target/hitgroup field. That read belongs to the AC ledger's own
    `dodx_get_shot_geom` (destructive, single-consumer); duplicating it here
    would either race it or guess independently of it. Deferred, not
    dropped -- see `ENGINE_STATS_EXPANSION_PLAN_20260909.md` §3.6b.
  - `scripts/test_stats_life_boundaries.py::test_shot_context_stream` locks
    the buffer isolation, the cvar gate, the match-context gate, and the
    single-detector invariant.

  Part of `ENGINE_STATS_EXPANSION_PLAN_20260909.md` wave 0, compressed to
  ship ahead of S10's first match day (2026-09-13) at the operator's
  request. Paired daemon-side change: multi-row batched INSERTs for the
  `ktp_*` tables (KTPHLStatsX), so this stream's burst rate cannot turn a
  slow INSERT into a UDP-intake stall for every other stream.
- **Capture observability contract** (`stats_logging.sma` 1.16.2 -> 1.17.0).
  Every half emits its producer version, schema contract, capability set,
  position cadence, and buffer sizes. All custom markers carry one monotonic
  producer sequence; end-of-half records report attempted, enqueued, dropped,
  and emitted counts for eight event classes. Static flag positions are
  idempotently re-emitted after the authoritative match context is confirmed,
  and cap-break context carries exact flag, victim, and incident identity.
- **Durable private life-boundary markers for continuous-respawn analytics**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.15.6 -> 1.16.0). The plugin
  now emits buffered `life_boundary` player actions for `start/spawn`,
  `start/context_live`, `end/death`, and `end/disconnect`, carrying explicit
  `matchid`, authoritative producer `half`, wall-clock `event_epoch`,
  map-relative `game_time`, team, class, and client slot. Producer context is
  cached only from KTPMatchHandler's `ktp_match_start` multi-forward and must
  agree with DODX's exact match id; empty/mismatched DODX context invalidates
  the cache and capture never infers a half mid-match. This is canonical capture only;
  it does not add a rating or publish player paths.
  - Warmup remains fail-closed: an empty DODX match id emits no boundary.
    Round-freeze events are not discarded. This first increment deliberately
    does not stamp `round_live`: MatchHandler's `dodx_set_stats_paused()` state
    is private to DODX and is not mirrored authoritatively by the public
    `dodstats_pause` cvar. Emitting that cvar would create false data; adding a
    trustworthy state field requires a later API or producer change.
  - The existing 0.5-second task detects empty-to-populated and changed match
    contexts before its no-flags early return. It baselines connected, alive
    players as `context_live`, covering the production ordering where the clan
    restart spawn precedes MatchHandler setting the match id. Observing the
    empty gap makes the same id reusable for the next half without suppressing
    its baseline.
  - Live disconnects close the life before recycled-slot capture state is
    cleared. Death ends are emitted from the existing `client_death` path, and
    spawns retain the existing assist-ledger reset before opening the new life.
  - Life markers use their own 64-entry high-priority ring instead of sharing
    the bursty damage/frag ring. Its enqueue API reports failure truthfully,
    baseline starts retry without marking a slot open, and its independent
    drop counter remains loud in the AMXX log.
  - `dod_stats_flush` now drains the private capture ring before every
    connected/bot/stats-pause early return. MatchHandler invokes that forward
    before clearing context, so already-buffered boundaries cannot arrive late
    and lose attribution.
  - `frag_context` and `damage` now also carry producer match/half plus
    `event_epoch`/`game_time`; the existing `assist` action carries the same
    four fields for a canonical companion ledger while retaining its generic
    rating-neutral action. The general line buffer is 768 bytes so the
    maximum-width clocked frag marker cannot be silently truncated.
  - `scripts/test_stats_life_boundaries.py` locks the marker schema and the
    ordering/gating invariants; CI runs it with Python before the native build.

  Deployment requires a full HLDS/AMXX process restart: MatchHandler's
  multi-forward consumer list is snapshotted when created, so late-loading only
  `stats_logging.amxx` correctly leaves producer context fail-closed.

### Fixed
- **Released as `stats_logging.amxx` 1.19.2 and deployed to the fleet 2026-09-10**
  — a release cut, not a change to this tree. Built from `2f585d28` (#99's merge
  commit, carrying #97 + #99) plus a version bump; md5
  `99b36650dd197c2071e6519c2609943e`, 29,596 B, compiled with amxxpc 2.7.33.5812.

  🔑 **Why it was cut from an older base rather than from `main`.** `main` carries
  `KSC_SCHEMA_CONTRACT` **24** (the `shot` capability, #102). The daemon deployed
  at the time authorised **23 only** — `ktpCaptureManifestAuthorizes` returns 1 for
  `== 23`, excludes `position` at 22, allows `team_membership` alone at 21, and 24
  falls through every branch to **0**. A 24-contract producer would have had four
  event families — `objective_attempt`, `grenade_entity`, `team_membership`,
  `position` — refused fleet-wide, **silently**. So the release was cut at 23.

  ⚠️ **The version bump is the point of the release, not incidental.** 1.19.1 had
  been shipped from two different trees, so the running build and its replacement
  carried the same label and only their md5s distinguished them. Verified on the
  compiled artifacts by inflating and cell-decoding — a raw `strings`/byte search
  is a false zero, because the payload is compressed *and* AMX stores one
  character per 32-bit cell: `1.19.2` 2 vs 0, `1.19.1` 0 vs 2, `1.20.0` 0 vs 0,
  against controls identical on both sides and a nonsense token at 0.

  📌 **`main` is deliberately ahead of what is deployed**, and this entry does not
  move it back. Once `migrate_027` is applied and the tip daemon (which gates on
  `>= 23`, a superset) is live, a build from tip becomes safe.

- **`team_membership` health telemetry no longer double-counts `attempted`**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.19.0 -> 1.19.1).
  `ksc_emit_team_membership` pre-incremented `g_kscAttempted` unconditionally
  at entry, then unconditionally called `ksc_buffer()` on its happy path --
  which itself increments `g_kscAttempted` again, the same shared counting
  every other buffered event type relies on. The result: every successfully
  buffered team-membership transition reported `attempted = 2x enqueued`
  with `dropped = 0`, since no drop path was actually taken. Confirmed
  corpus-wide (2026-09-07 regression audit): the ratio was exactly 2:1
  whenever nonzero, across every match checked, and alone was enough to
  fail `capture_authorization`'s per-half reconciliation on 93/93 real
  matches even where the underlying objective/capture data was fine. Fix
  moves the pre-increment onto each of the four early-return branches only
  (mirroring `ksc_grenade_record_drop`'s pattern), so `attempted` increments
  exactly once per call: on a drop branch, or once inside `ksc_buffer` on
  the happy path. No wire format change; only in-memory health counters.

- **Capout and last-flag-defense telemetry now requires the attacker to own
  every other flag** (`ktp_stats_capture.inc`, `stats_logging.sma` 1.16.1 ->
  1.16.2). The previous test only required the defender to own one flag. On a
  neutral or incompletely represented topology that one-sided condition could
  label ordinary central-point play as a capout threat. The shared predicate
  now requires at least two flags, exactly one defender-owned flag, and all
  remaining flags owned by the opposing team. Raw ownership telemetry is
  unchanged; ambiguous states fail closed instead of producing a derived tag.

- **Extension-mode gameconfig lookup now resolves the real game DLL through
  Metamod's declared `mm_gamedll` path when the engine-facing callbacks are
  anonymous trampolines** (`CGameConfigs.cpp`). This is the split-loader shape
  used by the bot lane: KTP AMX remains a ReHLDS extension while Metamod hosts
  the bot and loads `dod.so`. The fallback canonicalizes only the declared game
  DLL, opens it with `RTLD_NOLOAD`, verifies the `GiveFnptrsToDll` anchor belongs
  to that exact file, and then exposes its base to the existing signature
  resolver. It neither guesses via entity wrappers nor loads a second DLL.
  Direct production extension mode and ordinary Metamod-hosted KTP AMX retain
  their existing `pfnSpawn`/`MDLL_Spawn` paths. Lane B now fails before gameplay
  unless this resolves `g_pGameRules` and a valid DODX round clock.

- **Round restarts in timed match configurations can no longer drain stale
  cap-break candidates into phantom actions** (`ktp_stats_capture.inc`,
  `stats_logging.sma` 1.16.0 -> 1.16.1).
  The existing 0.5-second objective poll now observes DODX's authoritative
  half clock before evaluating any per-flag count drop. An upward engine rebase
  clears every pending killer; the projected clan-restart countdown and its
  completion baseline remain suppressed until zeroed occupancies have been
  refreshed. Match/half start and matching context end also clear the queue and
  force a fresh baseline, preventing warmup or previous-half candidates from
  crossing producer boundaries. If the authoritative clock is unavailable,
  the producer now remains persistently fail-safe: every poll clears pending
  candidates and refreshes live count baselines, and the first valid clock
  sample after recovery is consumed as a fresh baseline before attribution
  resumes. This intentionally disables cap-break attribution on untimed maps
  or while gamerules/clock resolution is unavailable rather than risking a
  phantom action. This uses the existing
  `dodx_get_round_time()` native and does not add a RoundState, ReAPI, or core
  module dependency.
  Disabling `ktp_stats_capture` now clears the same queue and arms a fresh
  baseline, so stale credit cannot cross a disabled/re-enabled interval.
  Confirmed DODX context loss/mismatch also resets the queue and clock baseline,
  covering force-reset and abandon teardown paths that intentionally do not fire
  the normal half/match-end forwards.

- **Teamkills no longer produce false missing-Frags diagnostics or cap-break
  candidates when DODX's DeathMsg fallback loses its TK bit**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.16.1).
  The producer derives an effective teamkill from either the forward's TK flag
  or two valid, connected players on the same Allies/Axis team. That result is
  shared by both candidate exclusion and `frag_context` emission. HLStatsX
  stores teamkills in `hlstats_Events_Teamkills`, while `frag_context` is an
  UPDATE contract for `hlstats_Events_Frags`; suppressing that marker is the
  only truthful behavior until Teamkills has an explicit context schema.

- **A newly started capture can no longer be missed by cap-break candidate
  selection** (`ktp_stats_capture.inc`, `stats_logging.sma` 1.15.5 ->
  1.15.6). Selection previously read the last 0.2-second cached capping team,
  so a kill between capture start and the next poll queued nothing even when
  the victim was on the active point. It now reads the live area state; the
  delayed poll still requires the capping team's in-zone count to fall before
  emitting a break.

- **`pd_dcp` was one `int` short on Linux/Apple, so every control-point pdata read returned its
  NEIGHBOUR.** The Linux `CControlPoint` layout carries FIVE extra ints before `owner`, not four.
  With four, every field from `owner` down sat 4 bytes early:

  | field | struct (was) | gamedata | actually returned |
  |---|---|---|---|
  | `owner` | 372 | `m_iTeam` 376 | the int below it — **0 for every CP, on every map** |
  | `default_owner` | 384 | `m_iDefaultOwner` 388 | — |
  | `flag_id` | 388 | `m_iIndex` 392 | **`m_iDefaultOwner`** (0/1/2, not an index) |
  | `pointvalue` | 392 | `m_iPointValue` 396 | **`m_iIndex`** |
  | `points_for_player` | 396 | `m_iCapPoints` 400 | — |
  | `points_for_team` | 400 | `m_iTeamPoints` 404 | — |

  Windows was already byte-perfect, which is why this only ever surfaced in production.
  One added `int` aligns all six against the shipped
  `entities.games/dod/offsets-ccontrolpoint.txt`.

  **Derived twice, independently.** From the published offsets above; and empirically from 65
  recorded prod matches, where `flag_id` was predicted exactly by each BSP's
  `point_default_owner` sequence on two maps — i.e. it was returning default ownership, not an
  index (`DoD-hud-observer/docs/dodx-cp-index-space-findings.md`).

  **Verified live in extension mode** on two maps chosen to disagree, via
  `dodx_objective_get_data`:

  ```
  dod_anzio   (all-neutral defaults)
    index=1..5  owner=0,0,0,0,0  default=0,0,0,0,0
  dod_flash    (default-owned)
    index=1..5  owner=1,1,0,2,2  default=1,1,0,2,2   <- the map's real layout
  ```

  Before the fix `CP_owner` read `0` for every CP on both, and `CP_index` returned the
  default-owner value — on anzio that is `0` for all five, so every CP claimed to be index 0.
  `m_iIndex` is 1-based, consistent with `SetObj` sending `cp_index = point_index - 1`.

  **What this fixes for consumers:** `CP_index` becomes the DLL's real index rather than an
  owner value, `CP_owner`/`CP_default_owner` become real at map load instead of neutral-for-all,
  and `points_for_player`/`points_for_team` stop being read off-by-one. This is the exact
  identity drift behind issues #5 and #8 — CP names attaching to the wrong flags on maps with no
  usable `point_index` (`dod_donner`, `dod_saints2_*`, `dod_merderet`).

  **Note for anyone chasing the territorial award:** `m_iPointValue` reads **0 on every CP** on
  both maps tested, so the recurring award is NOT stored there — the correction makes the field
  readable, not useful. `m_iCapPoints`/`m_iTeamPoints` do carry per-flag values (anzio 1,2,1,2,1;
  flash all 1). Deliberately not chased here.

  No gamedata change. `mObjects` seeding is left exactly as-is: the BSP `point_default_owner`
  pass still overwrites `owner`/`default_owner` after the scan, so this narrows the blast radius
  to making the pdata fallback correct rather than re-plumbing CP init.

### Fixed
- **Control point identity now comes from the game DLL instead of the BSP** (issues #5, #8, #11).
  The entity scan runs before the DLL has stamped anything: `FoundPoints`, `m_iNumPoints`,
  `m_bActive`, the whole `CControlPointMaster::ControlPointArray` and every `CControlPoint::m_iIndex`
  are zero at `SV_ActivateServer` and land together **2.0s of game time later**, when the master
  claims its points. Measured by raw pdata dump on a throwaway scratch server across `dod_anzio`,
  `dod_jagd`, `dod_saints2_b3e` and `dod_merderet`, on a cold boot and on a changelevel. The trigger
  is game time, not frames — frame 103 at ticrate 60 on boot, frame 58 after a changelevel, both at
  `t=3.000` — so the new resolver polls `FoundPoints` rather than counting frames.

  Ordering therefore had to be inferred from BSP `point_index`, which **25 of 97 shipped maps do not
  carry**. On `dod_saints2_b3e` all five points read `-1`, the reorder short-circuits, and CP order
  falls back to entity-scan order — so `SetObj(0)` ("allied 1st captured") landed on `flagmid`.

  `DODX_ResolveCPIdentityFromDLL` now reorders `mObjects` from the master's `ControlPointArray`,
  keyed on the `CControlPoint*` matched against the edict's `pvPrivateData` — exact pointer identity,
  not a heuristic, which is what makes it work where all three candidate keys fail (`point_index`
  absent, `targetname` collides — `dod_merderet` has two entities both named `flag 5` — and `flag_id`
  is 0 this early). It commits only on a complete bijection, retries until a 30s deadline, and leaves
  the existing order alone otherwise. Verified live: `dod_anzio`/`dod_jagd` report *order already
  correct* (no regression where the BSP path worked), `dod_saints2_b3e` reorders to a distinct 0..4,
  and `dod_merderet` follows the DLL down from 6 tracked points to the 5 the master actually claims.

  ⚠️ **The DLL's set is authoritative and is not always every `dod_control_point` on the map.**
  `dod_merderet` spawns six and the master claims five; tracking the extra one shifted every index
  after it. Side effect: `KTPScoreTracker`'s `check_all_cps_owned()` iterated all six on that map,
  including one the DLL never flips, so capout detection could never fire there. It can now.

  ⚠️ **A map with more than one `dod_control_point_master` is refused, not guessed at.** DoD supports
  grouped masters — that is why `m_sMaster` and `m_szGroup` exist on both classes — and **3 of the 72
  maps on the test tree ship two**: `dod_heutau`, `dod_overlord`, `dod_schwetz`. Taking the first
  produces a *perfect* bijection over that master's own subset, so the commit gate passes and every
  point the other master governs is silently dropped, with a log line identical to the legitimate
  `dod_merderet` case. `mObjects` is one flat index space and cannot represent grouped masters, so
  the resolver keeps the BSP order and logs why. Verified on `dod_schwetz` (12 CPs, 2 masters):
  refused, order untouched. (`dod_heutau` and `dod_overlord` do not load on this tree at all — 512
  precache limit and a missing sprite respectively, both reproduced identically with the stock
  module, so unrelated.)

- **`CObjective::SetObj` and `CObjective::InitObj` wrote the wrong cp id on the wire.** Both wrote
  `obj[].index`, while `Client_SetObj` parses the wire id as a direct array subscript — so with
  `index` defined as position + 1 every control point would land one slot out on the client. They now
  write the position. Not reachable from the fleet today (no deployed plugin calls
  `dodx_objective_set_data` or `dodx_objectives_reinit`), and it was equally wrong before this cut,
  when `index` held `flag_id`.

- **`InitObj` no longer reorders control points** (issue #11). Message field 3 is the DLL's *current*
  team, not the default owner, and the DLL has not applied default ownership when it sends this —
  measured on `dod_jagd`, where pdata `m_iDefaultOwner` reads 1/1/2 while field 3 arrives as 0 for
  all three. The reorder branch wrote that 0 into both `default_owner` and `owner`, so every control
  point read neutral until the first capture, wiping the BSP-seeded defaults for the whole first
  round. The branch is deleted rather than patched: it also needed `newCount == mObjects.count`,
  which fails on `dod_merderet`, and on `dod_saints2_b3e` the parse desynchronises and reads a CP's
  icon field as the count. The DLL-master resolve covers every map instead.

### Changed
- **`objinfo_t::index` has one meaning now: the 1-based control point number, always equal to the
  array position + 1**, from the first frame of the map. It previously meant three different things
  (raw pdata `flag_id` from the entity scan, 1-based `point_index` after the BSP reorder, and the
  DLL message value after an `InitObj` reorder). It is no longer sourced from `pd_dcp` at all — the
  seed read 0 for every CP that early anyway, measured — so array position is always the DLL's
  `SetObj` cp_index. Unchanged on every map where the BSP reorder already worked; on saints2-class
  maps it moves from a meaningless value to a correct one.
- `controlpoints_init` fires a second time only when the resolve actually changes the order, so
  consumers must re-read there rather than caching from the first fire. Maps whose order was already
  correct now fire it once, where an `InitObj` reorder used to fire it twice.

  🔻 **`KTPHudObserver` must drop its hardcoded CP remap in the same wave**, or it will double-permute
  saints2 and donner. Its `init_cp_index_remap()` carries `g_cp_dodx_of_dll = [1,2,0,3,4]` for
  `dod_saints2_b3e`/`_b2` and `[3,2,4,1,0]` for `dod_donner`. **Both are exactly what the resolver
  reads out of the DLL** — the saints2 table was derived from 65 recorded production matches by three
  independent statistical methods, the donner one from geometry and flagged in its own comment as
  never confirmed from event data. Reading `m_iIndex` directly reproduces both, which confirms the
  donner permutation and is a strong independent check on the mechanism; it also means the workaround
  and the fix now cancel each other out.
- **DODX CP-init diagnostic (`DODX_DEBUG_CP_INIT`) now logs `flag_id` and fires even when the
  reorder short-circuits.** Previously it sat *inside* the `bspCount == mObjects.count` gate, so on
  exactly the maps worth investigating — duplicate `point_index`, pseudo-CP count mismatch — it
  printed nothing. It now runs before the gate, records the gate's own decision, logs the
  DLL-assigned `flag_id` per scanned entity, and dumps the **full** BSP set rather than the
  point_index-filtered view (an entry dropped for a missing index is what a master/slave collapse
  looks like, so hiding it defeats the purpose).

  **No version bump: the shipped binary is unchanged.** The block is compile-time-gated and absent
  from a default build — verified by preprocessing both ways (`CP scan:` reachable 3× with
  `-DDODX_DEBUG_CP_INIT=1`, **0×** without). Enable with `-DDODX_DEBUG_CP_INIT=1`; costs ~25 log
  lines per map load, which is why it stays off in production.

  Warning set identical to master at `-m32 -O2 -Wall -Wextra` in all three builds (master baseline,
  ported-plain, ported-with-define): 46 warnings, byte-identical. Supersedes the parked
  `wip/dodx-cp-init-issue5` branch, which could no longer be merged — PR #9 renamed
  `DODX_ReadBSPPointIndices` to `DODX_ReadBSPControlPoints`, and a textually clean merge produced a
  loop iterating an array nothing populated.

### Added
- **`dodx_cp_identity_resolved()`** — reports whether `mObjects` is in the game DLL's control
  point index space, i.e. whether `DODX_ResolveCPIdentityFromDLL` committed on this map. It is a
  plain read of `g_cpOrderingFinalized`, the same latch the resolver sets and that the InitObj
  message path tests.

  It exists because the CP-identity change cannot roll out safely without it. `KTPHudObserver` is
  enabled on all 24 instances and its `init_cp_index_remap()` hardcodes the `dod_saints2_b3e` /
  `dod_saints2_b2` / `dod_donner` permutations that the resolver now derives from the DLL. Module
  and plugin cannot be swapped in one atomic step, so **both orderings of a staged rollout are
  broken without a query**: new module with old plugin double-permutes those maps, old module with
  new plugin un-permutes them. Gating the remap on this native makes one plugin build correct
  against either module.

  0 is returned for three distinct conditions, deliberately collapsed because the consumer's
  response is the same in all of them: the resolve has not landed yet (it needs 2s of game time
  after the map loads), it gave up — no `dod_control_point_master`, or more than one — or the
  module is running under Metamod, where neither the entity scan nor the resolver runs at all.
  The latch is cleared on `PF_changelevel_I` and again by the entity scan inside
  `SV_ActivateServer`, so it cannot carry a stale 1 into a map the resolver then gives up on.

  ⚠️ **Read it at the point of use, not once from `controlpoints_init`.** The resolver re-fires
  that forward only when it actually *changes* the order; on a map whose scan order was already
  correct — `dod_anzio`, `dod_jagd` — the latch flips to 1 and no second fire follows, so a
  consumer that samples it only at init would read 0 for the rest of the map.

### Changed
- **`dodx.inc`: the `CP_index` invariant is now scoped to extension mode.** The block stated
  unconditionally that `CP_index` reads back the DLL's cp index + 1. That holds only where the
  entity scan and the DLL resolve supply the ordering. On the Metamod path `Client_InitObj` case 2
  assigns `index` straight off the wire, and the resolver is armed only from the extension-mode
  `SV_ActivateServer` hook (`DODX_SetupExtensionHooks` runs behind `MF_IsExtensionMode()`, and
  `DODX_InitCPFromEntities` returns at its own `g_bExtensionMode` gate), so neither runs there.
- The same block said of an unresolvable map that *"there is no way to ask for it from a plugin"*.
  It now points at `dodx_cp_identity_resolved()`.

## [2.7.33] - superseded by the builds above

### Fixed — `register_message` and `set_msg_block` fail loudly in extension mode (core, #147 option B)

- In extension mode `register_message` handlers are never called and `set_msg_block` blocks nothing:
  both natives only write `msgHooks[]` / `msgBlocks[]`, which only the Metamod `C_MessageBegin` /
  `C_MessageEnd` hooks read, while the ReHLDS `IMessageManager` handler serves `register_event`,
  core and module handlers only. Both natives returned success, so a plugin relying on them looked
  healthy and did nothing. Lane B measured it: 783 `register_event("AmmoX")` calls against 0
  `register_message(AmmoX)` calls on the same server.
- In extension mode `register_message` now returns 0 (the documented failure value, falsy in Pawn;
  -1 would read as success to `if (register_message(...))`), registers nothing, and logs
  `[AMXX] register_message(msgid N, "handler") in plugin "x.amxx" was refused: register_message is
  not dispatched in extension mode; use register_event`. `unregister_message` returns 0 and logs.
  `set_msg_block` with anything but `BLOCK_NOT` returns 0, stores nothing, and logs, so
  `get_msg_block` reports `BLOCK_NOT`, which is what actually happens. A missing handler function
  still raises, as before.
- A log line, not `LogError`: a native error aborts the rest of the caller's `plugin_init`. Each
  distinct call logs once per plugin until plugins reload, so a runtime `set_msg_block` cannot flood
  the log.
- Metamod mode is unchanged: every new branch is gated on `!g_bRunningWithMetamod`, the flag
  `MNF_IsExtensionMode` already reports to modules.
- No message traffic changes, and no plugin behaviour changes: a refused handler is one that never
  ran. The fleet's callers today (KTPMatchHandler `msg_TeamScore` / `msg_RoundState`, KTPHudObserver
  `msg_round_state`, and stats_logging before 1.26.2) ignore the return value, so they only gain a
  log line per map load.
- `scripts/test_message_hooks_ext_mode.py` (CI, with `--selftest`) locks the gate, the 0 return,
  the no-raise logging and the once-per-call latch, and fails if `MessageHook_Handler` starts
  reading `msgHooks` — the point at which option A has landed and these refusals must go.

### Fixed

- **Delayed DODX context confirmation no longer contaminates schema-22 health**
  (`stats_logging.sma` 1.18.0 -> 1.18.1). MatchHandler's start forward can
  precede DODX publishing the same match id by several live bot frags. The
  forward now opens only a candidate: it emits no manifest, health, or per-half
  flag metadata until `dodx_get_match_id` confirms exact equality. First
  confirmation drains pending diagnostics, resets the new stream, emits its
  manifest as sequence 1, and admits the triggering fact as sequence 2; the
  existing zone poll then emits the armed life/ownership/flag baselines.
  Optional damage, frag, assist, and break diagnostics retain their explicit
  `matchid="-"`, `half=0`, `sequence=0` form while pending, but use an untracked
  async-buffer path and cannot authorize a never-confirmed candidate. Buffer
  ordering is independent of producer sequence, and direct flag positions fail
  closed while a candidate is pending. End-of-half health is emitted only for a
  confirmed stream; production authorization and strict health remain unchanged.

### Added

- **Schema-22 match telemetry** (`stats_logging.sma` 1.17.0 -> 1.18.0).
  Position sampling now defaults to two seconds after the four-match Denver 4
  volume audit; connected/alive gating, the five-second flush, 128-entry buffer,
  and per-type health/drop accounting are unchanged. Factual
  `KTP_OBJECTIVE_ATTEMPT` start/complete/stop markers poll the existing capture
  area state with a sequence-scoped attempt id, pre-attempt owner, team counts,
  and only `capture_stopped`/`context_reset` stop reasons. They do not infer
  participants, kills, walk-offs, or cap-break causes.
- **Factual grenade entity lifecycle.** Extension-mode DODX recognizes only
  `grenade`/`grenade2` at their first TraceLine, keys them by edict index+serial,
  and emits `dod_grenade_entity_tracked`. The bundled ReHLDS pre-call `ED_Free`
  hook (including normal `FL_KILLME` cleanup) emits
  `dod_grenade_entity_removed` exactly once for the same identity. Weapon IDs are
  restricted to 13/14/36; rockets 29/30/31, `monster_mortar`, and all other
  entities are excluded. Removal is generic and is never labelled detonation.
  Map-change bulk invalidation clears the independent 64-entry tracker without
  manufacturing removal events, and cannot mutate the existing `g_grenades`
  damage-attribution pool. A bounded per-engine-edict serial tombstone table
  deduplicates every native saturation loss by index+serial and forwards its
  exact count into `grenade_entity` producer health without a secondary pool to
  saturate. Public include docs and direct-dispatch test natives cover all three
  forwards.
- New objective/grenade quoted fields use a one-byte protocol sanitizer for
  quotes, backslashes, parentheses, CR/LF, controls, and DEL. Untrusted player
  names additionally replace angle brackets before canonical identity assembly,
  so they cannot spoof userid/auth/team; durable fields remain intact. Round
  restart/countdown suppression now
  closes active objective attempts with `context_reset` and admits no lifecycle
  start/complete until the fresh baseline has been consumed.

### Deferred

- Per-shot telemetry remains backlog-only. No schema field, marker, handler, or
  runtime collection was added in this cut; see `TELEMETRY_BACKLOG.md`.

### Fixed — `ksc_buffer`'s truncating `copy()` had no way to tell you it truncated

- `copy(g_kscBuffer[...], KSC_BUF_LINE_LEN - 1, line)` silently drops anything past
  `KSC_BUF_LINE_LEN - 1`. A truncated line doesn't fail loudly -- it just stops matching
  the daemon's regex, which is indistinguishable from the event never having fired. The
  buffer-full path already had this covered (`g_kscDropped`/`[KTP-STATS] dropped ...
  buffer full`); the length path did not.
- `ksc_buffer` now checks `strlen(line) >= KSC_BUF_LINE_LEN - 1` before the `copy()` and
  counts it in a new `g_kscTruncated`, reported by `ksc_flush` exactly like the existing
  drop counter (`[KTP-STATS] truncated N capture line(s) -- exceeded KSC_BUF_LINE_LEN
  (832), raise it`). The line is still enqueued truncated (partial data beats none) --
  this only makes the loss observable instead of silent.
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.17.0 -> 1.17.1)
- Console-only counter, same lifecycle as `g_kscDropped` -- not part of the
  `KTP_CAPTURE_HEALTH` per-half schema, so this needed no `KSC_SCHEMA_CONTRACT` bump and
  no daemon-side change.

### Fixed — `CTaskMngr`'s deferred clear ran on every frame depth, not just the outermost

- `startFrame()` decrements `m_bInStartFrame` and then destroys `m_Tasks` gated only on
  `m_bDeferredClear`. Since 2.7.25 that field is a depth counter rather than a bool, so a
  nested `startFrame()` reaches the clear with outer frames still iterating the vector —
  it frees the `CTask` objects an outer `executeIfRequired()` is standing on. That is the
  same use-after-free the deferral was built to prevent (gdb-confirmed on a New York 2
  core, 2.6.13); deferring merely moved *when* it happens.
- Second-order: the inner frame also consumed `m_bDeferredClear`, so the outer loop's
  break never fired and it kept indexing a now-empty vector against a `lastSize` cached
  before the clear.
- 2.7.25 converted `m_bInStartFrame` from bool to a counter on the stated reasoning that
  "every existing test is against zero, so the consumers needed no change". That holds for
  the producer in `clear()`; it does not hold here, because this site never tested the
  counter at all. The guard is now `m_bInStartFrame == 0 && m_bDeferredClear`, matching
  `CForward`'s `m_ToDelete && !m_InExec` and the message-hook `m_InExecution.size() == 0`
  — one rule across all three: the outermost frame owns the terminal transition, which is
  also how the 2.7.20 active-count double-decrement was resolved.
- No behaviour change at depth 1, which is every non-nested frame: the decrement reaches 0
  and the clear runs exactly as before.
- `scripts/test_reentry_guards.py` locks the shape at all three sites and carries a
  `--selftest` that reintroduces each historical defect and requires the check to reject
  it. Run against `main` before this change, it fails on the CTask site.

### Fixed — `dodx_send_ammox` accepted any `ammo_slot`, including the failure sentinel it tells callers to use

- The native clamped `count` and left `ammo_slot` entirely unvalidated, while its own
  include directs callers to take the slot from `dodx_get_grenade_ammo_index()` — whose
  documented failure return is `-1`. A caller doing exactly what the docs said could pass
  `-1` straight through.
- Nothing downstream catches it. `MSG_WriteByte` casts to `byte` with no range check, so
  `-1` is transmitted as `255` and an out-of-range slot silently becomes some other slot.
  Server-side this is truncation rather than memory corruption; the consequences are a
  client HUD desync on whatever ammo type owns the resulting slot — which does not
  self-correct until that type genuinely changes — and DODX's own `AmmoX` hook matching
  the bogus slot against `weaponData[].ammoSlot` and corrupting its tracked ammo.
- `ammo_slot` is now bounded to `0 .. DODX_MAX_AMMO_SLOTS - 1` and **rejected rather than
  clamped**, with `MF_LogError(AMX_ERR_NATIVE)`. Clamping was the tempting option and is
  the wrong one: slot 0 is a real ammo type, so clamping a failed lookup would write real
  ammo to the wrong slot — a silent, persistent wrong answer instead of a loud refusal.
  Rejecting also matches the house split (indices abort, values clamp) and this native's
  own `CHECK_PLAYER`, which already aborts for its other index parameter.
- Note this is not a regression of the 2.7.21 cleanup that converted this native's
  AmmoX-not-registered branch from an abort to `MF_Log` + `return 0`. That branch is an
  environmental failure with a documented `0` return; an out-of-range index is a caller
  bug, and the same entry kept out-of-range ids as genuine aborts.
- `dodx.inc` now states the accepted range, tells callers to check for `-1` first, and
  carries the `@error` line the abort requires — following `dodx_give_grenade`'s
  precedent. No in-repo plugin calls this native; `KTPGrenadeLoadout` and
  `KTPPracticeMode` pass in-range literals today, so nothing in the fleet begins aborting.
- `scripts/test_native_param_contracts.py` asserts the enforced range and the documented
  range agree, since the defect was the include and the native disagreeing rather than a
  missing check. Its `--selftest` reintroduces each shape and requires rejection; run
  against `main` both checks fail.

### Fixed — the `g_pCPMasterEdict` clear had no Metamod counterpart, and the reason it did not matter was recorded wrongly

- `DODX_OnSV_ActivateServer` clears the cached control-point-master edict per map;
  `ServerDeactivate` never did. Note the polarity is the reverse of this fork's usual
  trap — here the **Metamod** path is the deficient one — which is why the standing
  extension-mode parity audit would not have surfaced it.
- **It is genuinely harmless on this fleet, but not for the recorded reason, and the wrong
  reason was the dangerous part.** It was recorded as harmless because `DODX_GetCPMaster`
  self-revalidates. It does re-derive on a failed check — but its *first* action is
  `g_pCPMasterEdict->free`, a dereference of the very pointer that would be dangling. The
  revalidation cannot establish the liveness it depends on. Taken at face value, that
  rationale would justify deleting the extension-path clear as redundant, which would
  introduce a use-after-free on the only path the fleet actually runs.
- The real reason is mutual exclusion: `DODX_SetupExtensionHooks` registers the
  `SV_ActivateServer` hook only under `g_bExtensionMode`, and dodx's `DLL_FUNCTIONS` table
  is installed only when Metamod calls `GetEntityAPI2`, which nothing does in extension
  mode. The two teardown paths cannot both be live, and the fleet only ever runs the one
  that has the clear. `ServerDeactivate` is compiled into the shipped `.so` (`USE_METAMOD`
  is defined for the vendored headers) — dead code, not absent code.
- `ServerDeactivate` now clears it too, so the invariant its declaration comment asserts
  ("cleared on map change so a freed edict from the previous map can never be read") is
  true on both paths rather than only one. Zero runtime effect on the fleet.
- `DODX_GetCPMaster` carries the tripwire, in the shape `KTPTriggerGeom.h` already uses
  for the analogous reset: the clears are load-bearing, the in-function guard does not
  substitute for them, do not drop either as redundant.
- Pre-existing at `16464b57` on the tier-2 lineage, byte-identical, so this is not recent
  drift.

## [2.7.32] - 2026-08-26

### Reverted

- `8d818deaf` (dodx: split the InitObj reorder latch from the ownership refresh) was
  reverted. It was reviewed NOT-APPROVED for a fleet cut and reached `main` by being swept
  into the #41 branch, not by its own PR. See the revert commit for the reasoning.

### Fixed — a break candidate could credit a `cap_break` to a reconnecting player

- `g_kscBreakQ` holds raw client indices, and `ksc_clear_player` never swept it, so a
  killer disconnecting inside the ~2.5s break window (`KSC_BREAK_WINDOW` polls) left a
  live candidate pointing at a slot the engine can hand to the next player to connect.
  `ksc_emit_break`'s `is_user_connected` check passes for the new occupant, so the break
  was credited to a player who never made it.
- Disconnect now zeroes the slot's queued killer **and victim** entries
  (`ksc_break_purge_player`, called from `ksc_clear_player`; `g_kscBreakVictim` feeds
  `break_context`'s victim identity, which would otherwise name a recycled slot's new
  occupant). The entries are zeroed rather than removed: the dead victim's delayed zone
  decrement still consumes a queue slot in FIFO order, so removing the entry would shift
  that drop onto the next queued candidate — a different misattribution. A zeroed
  breaker fails `ksc_emit_break`'s existing range guard and the break goes uncredited,
  which is the honest outcome; a zeroed victim renders as `"-"` in `break_context`,
  which that emitter already defines for an unavailable victim.

### Changed — `dodx_give_grenade` distinguishes "already holds one" from a real refusal

- The DLL's refusal signature is identical whether the player is at capacity or something
  is genuinely wrong, so every refused pickup returned `-1` and plugins logged it as a
  failure — ~75k fleet-wide "failures", most of them benign. The native now reads the
  grenade's ammo slot **before** spawning the entity: a refusal with the slot already
  holding one returns **`2`** (benign); `-1` now means refused with an empty or unreadable
  slot — the case actually worth logging.
- Success (`1`) and error (`0`) paths are unchanged, and every non-`1` still means
  "entity not granted", so existing callers (`KTPGrenadeLoadout` `:307`,
  `KTPPracticeMode` `.grenade`) keep working — they just keep mislabelling `2` as failed
  until their own follow-up change consumes the new code.
- ⛔ **Not part of the pinned 2.7.32 ABI-wave artifacts.** Those are hash-pinned to their
  review; this rides the next dodx cut.

### Fixed — per-half `KTP_CAPTURE_HEALTH` was silently lost on H2→OT and OT→OT

- KTPMatchHandler's `ktp_half_end` fires exactly once, hardcoded `half=1`, and
  `ktp_match_end` fires only at true match end — so the only signal an H2→OT or OT→OT
  boundary sends the producer is the next `ktp_match_start`. `ksc_on_match_start` reset
  the health counters there without emitting them, so the outgoing half's health record
  (the reconciliation row for every event type) never reached the log. Observability
  loss only: the data lines themselves were flushed before the reset.
- `ksc_on_match_start` now flushes and emits the outgoing half's health record first,
  guarded on a still-populated producer context. The normal H1 end is unaffected —
  `ktp_half_end` already emits and clears the context, so the guard is false there. A
  half aborted and restarted under the same id now produces a health record set for
  each segment; the daemon already keys health on (matchid, half, sequence) and the
  later set's `sequence_last` supersedes.

### Fixed — dodx: CP ownership was never re-seeded after a round restart (#10)

- **From round 2 onward, `CP_owner` reported the pre-restart ownership on every
  default-owned map** (`dod_donner`, `dod_kalt`, `dod_flash`, `dod_saints2_*`). The DLL
  resets each CP's `m_iTeam` to its default on `sv_restartround` but broadcasts nothing
  extension mode intercepts: the only InitObj that arrives carries `newCount=0` (38,903
  such messages over 9 days on Denver 27015, zero usable ones), and no SetObj is sent.
  Both halves of the message path are therefore unreachable, which is why the reviewed
  latch-split candidate (`8d818deaf`, reverted) could not fix it either.
- dodx now polls each CP's own pdata `m_iTeam` (~2/s, via the module frame callback) in an
  **arm-then-level** scheme: a CP arms on proof the DLL has stamped it (a nonzero read, or
  any change from the scan-time read), and from then on any divergence between `m_iTeam`
  and `owner` — a change no SetObj delivered, i.e. the restart reset — is corrected and
  `controlpoints_init` re-fires so consumers re-read the full snapshot. Arming exists
  because `m_iTeam` reads 0 until the DLL stamps CP state ~2s into the map, and a level
  copy in that window would wipe the BSP-seeded defaults (#9); level-comparing after the
  arm is what catches a capture-then-reset that lands inside a single sampling window.
- The sync writes `owner` only — never `default_owner` (the BSP seed) and never the
  `dod_control_point_captured` forward, which would invent captures in stats. Reads
  outside 0..2 are discarded and cannot arm, so a wrong per-platform layout degrades to
  today's behaviour instead of corrupting `owner`.
- **Extension mode only.** Under Metamod the registration sites never run, so behaviour
  there is unchanged (and undiagnosed — no warning fires).

### Fixed — `KTP_FLAG_POSITION` only ever emitted for the map the server booted into

- **The one-shot task that emits flag positions was armed from `controlpoints_init`, and in
  extension mode that forward runs *before* the map-change path that wipes the task list.**
  dodx fires `controlpoints_init` from its control-point entity scan during `ServerActivate`;
  `KTPAMX_ReloadPlugins()` runs later in the same activation and calls `g_tasksMngr.clear()`.
  On a cold boot that path is never taken (`KTPAMX_InitAsRehldsExtension()` returns early), so
  the task survived and the marker appeared — which is why the loss looked map-specific rather
  than changelevel-specific. This is a divergence from Metamod mode, where the equivalent clear
  happens in `C_ServerDeactivate_Post`, at the end of the *previous* map.
- The deferral itself is unchanged and still deliberate: `log_message()` does not reach the game
  log from inside `controlpoints_init`, while `log_amx()` at the same instant does. The task is
  now *also* armed from `plugin_cfg`, which `KTPAMX_ReloadPlugins()` executes after the clear, and
  a pending latch keeps it to one emit per cache refresh no matter which arm survives.
- Measured on Denver 27018, 08/21 03:01 through 08/24 12:25: **245 `controlpoints_init` fires,
  245 map loads, 5 emissions — one per server start, all `dod_anzio`.** Control: `KTP_FLAG_STATE`
  and `position_sample` both appear in the game log on non-boot maps (3,144 and 13 lines in a
  single mid-day map load), and both come from tasks registered in `plugin_cfg` — so
  `log_message()`, the game log and `plugin_cfg`-armed tasks all work after a changelevel.
- `ksc_flag_positions_task` now logs once when it emits. The forward's own diagnostic proved it
  fired and nothing proved the emit happened, so the two halves lived in different log files and
  could not be compared.

### Fixed — `mp_timelimit 0` disabled cap-break attribution with no diagnostic

- `dodx_get_round_time()` documents `-1.0` for "no time limit", so `mp_timelimit 0` — a
  legitimate server setting — keeps `ksc_break_observe_round_clock()`'s unavailable
  branch taken on every poll. That branch is deliberately fail-closed (an occupancy drop
  cannot be told apart from a round-reset collapse without the clock) and stays so; the
  defect was that nothing anywhere said the feature was off.
- The producer now announces a **sustained** unavailability once per episode
  (`KSC_ROUND_CLOCK_WARN_POLLS` consecutive polls, ~10s — short bursts around gamerules
  setup stay quiet), and a valid reading re-arms the diagnostic. Behavior of the
  suppression itself is unchanged.

### Fixed — the cap-break containment test could not load on this fleet

- **`stats_logging.amxx` was built with `#include <fakemeta>` and would have failed to load on all
  24 instances.** `fakemeta.inc` carries `#pragma reqlib fakemeta`; the fleet's `modules.ini` lists
  only `amxxcurl`, `reapi` and `dodx`, and no fakemeta module ships with the stack. The compile
  succeeded because `amxxpc` only needs the include — the module table is resolved at LOAD time.
- Repointed at `dodx_get_user_bounds` and `dodx_area_get_bounds`. Behaviour is unchanged: still
  box-vs-box containment, still nearest-zone-centre as a tie-break, still no tunable radius.
- The per-flag entity cache and its resolver are gone — `dodx_area_get_bounds` takes the CP index,
  validates it, checks the edict and rejects a zero-volume box itself. The map-start
  “zones usable on N of M flags” line is kept, now driven by the native.
- Verified by inflating the built artifact and reading its library table: the old build declares
  `fakemeta`, this one declares only `dodx`. **A clean compile does not prove a plugin will load.**

### Added — capture-zone and player bounding boxes (dodx)

- **`dodx_area_get_bounds(index, Float:mins[3], Float:maxs[3])`** and
  **`dodx_get_user_bounds(id, Float:mins[3], Float:maxs[3])`** expose the
  world-space `absmin`/`absmax` of a capture zone and of a player. Both read
  `pEdict->v.*` straight from the HL SDK, so they work in **extension mode** —
  which is the point: the only existing way to ask these questions from Pawn is
  fakemeta's `pev(ent, pev_absmin)`, and `fakemeta.inc` carries
  `#pragma reqlib fakemeta`. A plugin that includes it will not LOAD on the KTP
  fleet, whose `modules.ini` lists only `reapi`, `dodx` and `amxxcurl` and whose
  artifacts ship no fakemeta module at all.

- **Motivation: cap-break attribution cannot use a radius around the control
  point.** The flag prop and its `dod_capture_area` trigger are separate
  entities and are not co-located — across the map pool some control points sit
  entirely outside their own zone, and on `dod_jagd` the separation runs to
  thousands of units. A prop-anchored radius is therefore simultaneously too
  small on one map and far too large on another, whatever value it is given, so
  the test has to be containment rather than distance.

- **Player bounds, not just the origin, because GoldSrc decides trigger
  membership by BBOX OVERLAP.** A point-in-box test on the origin rejects
  players the engine itself counts as inside — under-counting in a new way while
  looking stricter and more correct. The box also reflects stance, so a prone
  player is measured as the flatter volume the engine actually uses.

- **A zero-volume zone returns 0 rather than reporting an empty box.** Such a
  box matches nothing, which reads downstream as "this flag never sees a
  capture" — indistinguishable from a flag nobody contested, and exactly how
  this class of bug survives a season unnoticed.

### Fixed — cap-break attribution now tests the capture zone, not a radius

- **`ktp_stats_capture.inc` picked the flag for a cap break by 2D distance from the
  flag PROP, accepting anything within a fixed radius.** The prop is not the zone: on
  `dod_jagd` the trigger is among the smallest in the map set yet sits ~5,555 units from
  its own flag entity, and on 8 flags across the pool the control point is not inside the
  zone footprint at all. So the radius was simultaneously too small on some maps and far
  too large on others, and no single value fixes both.
- **It now asks whether the victim was inside the capture zone**, reading the zone's
  bounding box off its entity (`CA_edict`) at runtime. Measured on the S10 pool, 5 of 11
  maps under-counted cap breaks under the old test, and only 40% of control points could
  ever report one.
- **Box-vs-box, not point-in-box.** GoldSrc decides zone membership by bbox overlap, so a
  point test would have rejected players the engine itself counts as in-zone.
- **The tunable constant is gone rather than retuned.** Nothing here needs a per-map value,
  so the map pool can change without silently invalidating the test — which matters with
  the pool being cut and swapped shortly before a season opens.
- **A flag with no usable zone is now loud at map start** rather than discovered later as
  missing rows: `controlpoints_init` reports how many flags resolved a usable zone, and a
  zero-volume box is rejected instead of silently matching nothing.
- Requires `fakemeta` in `stats_logging.sma` for `pev()`. Plugin only — no module or
  engine change. `stats_logging` 1.15.6 → 1.15.7.

### Fixed — a stale `mm_gamedll` localinfo hard-failed "server" gameconfig resolution (core)

- On a non-Metamod host, any non-empty `mm_gamedll` localinfo whose declared DLL could
  not be proven loaded made `ResolveLibraryInfo("server")` return false with no fallback,
  permanently null-caching "server" resolution for the process. `localinfo` is settable
  from any cfg or rcon and survives map changes, so a stale value silently disabled the
  feature. The two failure shapes are now told apart: a declared object that **is**
  mapped but fails the anchor identity check still fails closed (trusting it risks
  CRC'ing the wrong binary); one that is **not mapped at all** is a stale localinfo — it
  logs and falls through to the engine entity interface the non-declared path already
  trusts. (Fleet swept 2026-08-25: no live instance carries `mm_gamedll` on its command
  line or in any cfg, so the failure was latent here, not live.)
- Same block: the split-loader resolver's `dlopen` probe now uses `RTLD_LAZY |
  RTLD_NOLOAD`. `RTLD_NOW` promoted an already-mapped, lazily bound game DLL to eager
  relocation and could hard-fail resolution on an unrelated unresolved symbol; the
  helper only dlsyms one exported symbol, so lazy binding is sufficient.
- **Ships as core** (`ktpamx_i386.so`), not a plugin — this is `amxmodx/CGameConfigs.cpp`.

### Changed — ReHLDS API version gate

- **`REHLDS_API_VERSION_MINOR` 6 → 16 in `public/resdk/engine/rehlds_api.h`,
  matching KTP-ReHLDS.** This copy declared **6** while its vtable already carried
  the KTP entries, so the guard in `mod_rehlds_api.cpp:38`
  (`majorVersion != 3 || minorVersion < 6`) accepted *any* engine from ReHLDS 3.6
  onward — including a stock upstream engine whose `IRehldsHookchains` has 56 slots
  against this header's 67, and whose slot 42 is `SV_ShouldSendConsistencyList`
  rather than KTP's inserted `SV_UpdatePausedHUD`.

  This is not symbol resolution. The class is pure-virtual and every call is
  `vtable[N]` with `N` fixed at compile time; the only dynamic lookup
  (`VREHLDS_HLDS_API_VERSION001`) succeeds regardless. A mismatch is therefore a
  **silent wrong-virtual-call** on every slot past 41, not a load failure.

  This header stays a deliberate **67-entry prefix** of the engine's 69 — safe,
  because nothing in the core or DODX calls the last two slots (`SV_Rcon`,
  `Host_Changelevel_f`). Only the version number moved; no virtual was added,
  removed or reordered, so the layout is unchanged.

- **A rejected API no longer fails silently in extension mode.**
  `GiveFnptrsToDll`'s `if (RehldsApi_Init())` had **no else branch** — a failed gate
  skipped every extension hook registration (`SV_ActivateServer`, `PF_RegUserMsg_I`,
  `SV_ClientCommand`, `SV_InactivateClients`, `AlertMessage`, …) and the server ran
  on with no forwards and no match handling, printing nothing. It now prints a FATAL
  line naming the required version.

- **DODX now asserts the version itself.** `moduleconfig.cpp` dereferences hookchain
  slots up to 67 but had no gate of its own — it relied entirely on the core leaving
  `RehldsHookchains` null, which is transitive protection, not a check. It now reads
  the version through `MF_GetRehldsApi` and refuses to register hooks on a mismatch.
  `GetMajorVersion`/`GetMinorVersion` are the first two slots of `IRehldsApi` and have
  never moved, so they are safe to call on precisely the engine this guards against.

⚠️ **This makes the next activation a coordinated, all-four-in-one-swap wave.**
Engine + core + reapi + DODX must stage together and swap at the same nightly
restart. The guard is one-directional — it fires only when the *engine* is behind —
so **modules-first is the sanctioned order**: a module ahead of the engine now
refuses loudly, while an engine ahead of the modules still loads silently and
corrupts. Do not stage the engine alone.

**A RE-CUT of 2.7.31, not a rebuild of it.** 2.7.31 and `main` were developed in
parallel and neither contained the other:

- 2.7.31 carries the tier-2 sensors (`dodx_get_shot_geom` and friends) and the
  per-map ammo registry. `main` has none of it -- `main`'s `product.version` was
  still **2.7.27**, a full release behind the fleet's live 2.7.28.
- `main` carries the `pd_dcp` fix: the Linux/Apple `CControlPoint` layout is one
  `int` short, so every control-point pdata read returned its neighbour. 2.7.31
  does not have it.

Merging them touches `dodx.h` and `moduleconfig.cpp`, so the compiled module
changes and **2.7.31's pinned `ac8d4e393e5fcca3679a6d63fa28bdaa` no longer
describes this tree.** A pin that survives a base change is a pin that lies, so
the version moves rather than the md5 being silently reused.

⚠️ **No md5 is pinned here yet.** The shipping artifact is whichever build is
actually reviewed and staged; pinning one from a verification build would create
a second binary wearing the same version number, which is the trap 2.7.29 and
2.7.30 already fell into.

⚠️ **Activation order still applies:** the module must activate no later than any
plugin rebuilt against it. `KTPMatchHandler` 0.10.166 calls `dodx_get_shot_geom`
unconditionally and natives resolve at load, so a plugin ahead of the module is a
load failure, not a degraded mode.

Merge conflict resolution: one hunk in this file, both sides kept. `dodx.h` and
`moduleconfig.cpp` merged cleanly.

## [2.7.31] - 2026-08-16

**DODX only. The core module is NOT part of this cut** — it stays 2.7.27
(`8b06d8a24eef8313034ec5283f63fbcb`). Bumping `product.version` rebuilds the core binary as a
byproduct; that binary is not a release and must not be staged.

**Base: a merge, not a rebase.** `tier2/weapon-fire-aim-error` (`16464b57`, which carries the live
fleet base `ef6e9fa5` plus Jimmy's PR #16 scoring clock and the tier-2 shot-geometry sensors) merged
with `fix/dodx-runtime-ammo-index` (`4c48f60a`, nine commits resolving the grenade ammo slot per
map). The two branches **diverged from master, neither lagged the other**, and **neither is
shippable alone**:

- The ammo branch has no `dodx_get_shot_geom`. Live `KTPMatchHandler` calls it unconditionally, and
  natives resolve at load — a cut without it is a plugin **load failure**, not a degraded mode.
- The tier-2 branch has none of the ammo work, which is what `KTPGrenadeLoadout` and
  `KTPPracticeMode` are blocked behind.

Post-merge check on a number that moves if a conflict was resolved wrong: `base_Natives` is **81** =
master's 74 + tier-2's 6 + the ammo branch's 1, no duplicate entries; `cp_Natives` 6 and
`stats_Natives` 16 unchanged.

🔻 **2.7.30 (`9e549d84010ba058a080092a86c77dcd`) is RETIRED — built, never shipped, do not deploy
it.** It was cut from `tier2/weapon-fire-aim-error` alone, so it is functionally identical to the
fleet's live 2.7.28: the only files that changed between the two are `build_linux.sh` and a two-line
doc-block opener in `plugins/include/dodx.inc`, with **zero** C++ under `modules/`. A new md5
carrying no change. This cut is numbered **2.7.31** rather than reusing 2.7.30 because a version
number that names two differently-based binaries is exactly the trap that 2.7.29 already fell into.

⚠️ **Activation order: the module must activate no later than any plugin rebuilt against this
include set.** A plugin calling `dodx_get_grenade_ammo_index` fails to load against the fleet's live
dodx, and natives resolve at load.

**Shipping artifact — `dodx_ktp_i386.so` md5 `ac8d4e393e5fcca3679a6d63fa28bdaa`** (built 2026-08-16 from
`8ce853c1`, `build_linux.sh` with `KTP_NO_STAGE=1`, GLIBC 2.35 / Ubuntu 22.04; the module self-reports `2.7.31.5620`).
⚠️ **Do not rebuild to re-verify** — AMXX bakes a per-minute build timestamp, so a rebuild churns this
md5. Verify by this md5, never by the banner.

> Core source is unchanged, but the core BINARY is not identical — `product.version` feeds
> `support/generate_headers.py`, so the version bump alone changes `ktpamx_i386.so` (this build:
> `56bb05906aed3bf0310aa59dfef1b3a6`). It is a byproduct. **Only the DODX artifact ships**; the fleet core stays
> 2.7.27 (`8b06d8a24eef8313034ec5283f63fbcb`).

⚠️ **Pair this with `KTPGrenadeLoadout` 1.0.12 in the SAME 03:00 swap.** The fleet-live 1.0.11
gates its `dodx_give_grenade` call on `currentCount == 0`, and this cut changes
`dodx_get_grenade_ammo`'s failure return from 0 to **-1** — so on any path where the getter
cannot read (notably a first spawn before that player's first PreThink sets `ingame`), 1.0.11
skips the give and then writes ammo to a player with no grenade entity. 1.0.12 gates on
`<= 0`. `KTPPracticeMode` does not call the getter and can follow separately.

### Added
- **The compile-only Lane B core now tracks DODX weapon counters for bots.**
  `KTP_LANE_B_FAKECLIENTS` both registers fake clients as AMXX players and
  enables DODX's bot counter path in extension mode. Without the second half,
  `ignoreBots()` discarded every bot shot and `get_user_wstats()` returned no
  weapons even though the match produced kills. Ordinary builds do not define
  the flag and retain the existing production bot exclusion.

- **Lane B can cover StatsMe weapon statistics with its all-bot roster**
  (`stats_logging.sma` 1.15.3 -> 1.15.4). A build carrying the compile-time
  `KTP_LANE_B_BOT_WEAPONSTATS` flag permits bots through `dod_stats_flush`,
  but only while both `sv_lan 1` and `ktp_testmatch_enabled 1` are active.
  Normal production builds do not define the flag and retain the existing bot
  exclusion. This lets the ephemeral match exercise the real DODX counters,
  `weaponstats`/`weaponstats2` log format, HLStatsX parser, and
  `hlstats_Events_Statsme` writes without weakening fleet behavior.

### Fixed
- **An off-point kill can no longer steal a later cap break**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.15.4 -> 1.15.5). A victim
  must now be within 512 horizontal units of the closest point their team is
  actively capturing before the killer enters that point's break queue. The
  area API exposes only aggregate team counts, so proximity is the available
  per-player discriminator. Lane B validates 300-unit on-point and 900-unit
  off-point cases on `dod_anzio`; revalidate this provisional radius when bot
  waypoints make additional match maps testable.

- **Projectile killers could be credited with assisting their own kill**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.15.2 -> 1.15.3). DODX can
  deliver a missing or degraded `client_death` killer for projectile kills
  even though the preceding `client_damage` forward identified the final
  attacker correctly. Assist attribution now tracks that most recent enemy
  attacker per victim and excludes it alongside the death callback's killer.
  The state is cleared on spawn, death, and slot reuse so it cannot leak
  between lives or players.

- **Flag positions (`KTP_FLAG_POSITION`) never reached the game log**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.15.1 -> 1.15.2). Every
  Lane B run since the feature was added produced zero
  `ktp_flag_positions` rows, silently — no error anywhere. Root-caused
  with a diagnostic build (log_amx() calls before/after every step of
  `controlpoints_init()` and inside `ksc_emit_flag_position()`), not
  guessed: the forward fires with entirely correct data (right flag
  count, right names, right owners, right x/y — all confirmed live) and
  `log_message()` returns normally, but nothing it writes ever reaches
  the game log at that exact point in map load, while `log_amx()` calls
  made in the same forward at the same moment land fine. Same class of
  early-init unreliability under ReHLDS extension mode that
  `stats_logging.sma`'s own `plugin_cfg`-not-`plugin_init` comment
  documents for `set_task` (~10% failure rate) — `log_message()` just
  happens to be the thing that's unready this time instead.
  Fixed the same way: don't call the unreliable-this-early thing
  synchronously from `controlpoints_init()` at all. Flag data
  (name/owner/count) is still gathered there — those reads were never
  the problem — but the actual `ksc_emit_flag_position()` calls are now
  queued via a one-shot `set_task(1.0, ...)` and run from a new
  `ksc_flag_positions_task()` slightly later, by which point every other
  early-init marker in this codebase is already reliable.

### Changed
- **Position broadcast interval, 30s -> 5s** (`ktp_stats_capture.inc`,
  `stats_logging.sma` 1.15.0 -> 1.15.1). Operator call: at 30+ deaths/half
  over a 20-minute half, 30s left too few samples per life for
  positional/"holding" analysis to be useful. Still a reasoned-not-measured
  value — at a full ~17-player roster this adds ~204 rows/min, under the
  damage ledger's existing 1,100-1,500 rows/match direct-INSERT volume, so
  not a new dominant source, but real EPS impact (specifically the
  `KSC_BUF_MAX_ENTRIES` buffer's `[KTP-STATS] dropped` counter) still needs
  validating on a live Lane B run before this is trusted in production —
  same as `KSC_LAST_FLAG_RADIUS`'s own precedent. Game-thread cost of the
  task itself is not a concern at any of these intervals: it only reads
  cheap native state for connected/alive players and buffers, with no
  synchronous I/O in the task itself (that's deferred to the existing 5s
  flush task).

### Added
- **Periodic roster-position broadcast** (`ktp_stats_capture.inc`,
  `stats_logging.sma` 1.14.0 -> 1.15.0). Every `KSC_POSITION_BROADCAST_SECS`
  (originally 30s, since raised to 5s — see the constant's own comment),
  one `position_sample` marker per connected, alive player:
  team, `(x, y, z)`, and `game_time`. Raw facts only, on purpose — no
  "is this player holding forward territory" or "is this a solo cap"
  judgment happens here; that classification belongs entirely in the query
  layer, reading this data plus `ktp_flag_positions`. Same data feeds two
  deliberately-deferred consumers: positional/"holding" stats and (later)
  ninja-cap detection — see KTPInfrastructure's
  `tests/e2e_stats/NEXT_PHASES.md`.
  - Flat and unconditional, not event-triggered, so it can't bias toward
    moments something else already judged interesting — same principle the
    ninja-cap deferral was parked on.
  - Dead players are skipped — no meaningful map position between death and
    respawn.
  - Live-verified via a short Lane B run (2026-08-13): 129 real samples
    landed with correct team/position/game_time and correct `match_id`/
    `half` gating (`NULL`/0 during warmup and halftime, tagged during live
    play) — matching `ktp_damage_events`'s established gating exactly.
  - **Bug caught by that same live run, not by compilation**: the task
    callback was declared `stock` instead of `public`. It compiled clean
    (`stock` doesn't error) and registered via `set_task` without error, but
    silently never fired — `set_task`'s name-based dispatch only reaches
    `public` functions, matching `ksc_flush_task`/`ksc_zone_poll_task`.
    Zero samples in a full 4-minute run was the tell; fixed and re-verified
    before this was considered done.

- **Break context, flag positions, and last-flag-defense for HLStatsX**
  (`ktp_stats_capture.inc`, `stats_logging.sma` 1.13.0 -> 1.14.0).
  - `flag_position` — static per-flag `(x, y)` from `CP_origin_x`/`CP_origin_y`,
    fired once per `controlpoints_init()` (every map load, including
    warmup/halftime reloads — harmless, the daemon side upserts on
    `(server, map, flag_index)`). Unbuffered, matching `KTP_MATCH_*`'s shape
    rather than the ring buffer — rare events, nothing to batch.
  - `break_context` — a follow-up marker on every `cap_break`, same
    buffer-then-daemon-UPDATE technique `frag_context` uses: `contester_count`
    (the capping team's in-zone count just before the break — how big the
    push being repelled was), `time_remaining` (`CA_time_remaining` at break
    time — lower is more "clutch"), `is_capout` (did this break save the
    defending team from dropping to zero flags — they own exactly one, this
    one, right now).
  - `frag_context` gains `k_position`/`v_position` (killer/victim position at
    the kill, previously not captured on ordinary frags — only on
    assists/breaks) and `is_last_flag_defense`. **Deliberately keys off KILL
    POSITION relative to the defended flag, not the break queue** — a
    defender who kills a would-be ninja before they start capping is
    defending just as much, and the break queue structurally cannot see a
    kill that never touched a capture zone. `KSC_LAST_FLAG_RADIUS` (1000
    units, 2D) is a starting estimate, not a measured one — validate with
    staged defense kills at known distances before trusting it.
  - Shares the `ksc_team_flag_count()` test between `is_capout` (on breaks)
    and `is_last_flag_defense` (on kills) — both are really the same
    question ("does this team own exactly one flag right now") asked at two
    different event types, per the operator's correction that a defense kill
    is not only visible through a completed break.
  - Needs matching `hlstats.pl` handlers and three new/extended tables,
    shipped alongside in KTPHLStatsX.

- **Per-hit damage ledger for HLStatsX** (`ktp_stats_capture.inc`). Every
  `client_damage` hit — enemy, team, and self alike — now emits a `damage`
  marker: attacker, victim, weapon, raw damage, a **capped** damage value,
  hitplace, and `game_time`. No new hook; extends the `client_damage`
  forward already hooked here for assist attribution, which is why
  `wpnindex`/`hitplace` are no longer `#pragma unused`.

  **Damage is capped at 100** (`KSC_DAMAGE_CAP`) in a second column alongside
  the raw value. DoD's raw per-hit damage is the nominal weapon value with
  multipliers applied (headshot, wallbang) and is not clamped to a player's
  actual 0-100 HP pool — a single hit can log 400+. Un-capped, that number
  says "how strong this weapon+hitzone combo is on paper," not "how much
  this hit mattered," which is the wrong quantity for a per-player stat.
  Same convention CS2 uses. Raw is kept alongside it — nothing is discarded —
  but any KTPR-facing consumer should read the capped column.

  `game_time` (`get_gametime()`, seconds since map start) stands in for
  "tick" from the original phase spec — AMXX exposes no raw network tick
  counter to Pawn. Documented as a substitution, not claimed as something it
  isn't.

  **`KSC_BUF_MAX_ENTRIES` raised 48 -> 128.** ~1,100-1,500 hits/match (a
  prior live audit) dwarfs the ~150-400 kills/match that sized the shared
  capture buffer before frag_context and this landed on the same buffer.
  Needs the same empirical drop-line check the line-length budget got in the
  prior unit — see `KTPR_DEPLOYMENT_PLAN.md` Unit 6 for the run.

  Needs a matching daemon table and handler, shipped alongside in
  KTPHLStatsX. **Not** queued through the daemon's generic `recordEvent`
  batching (that machinery is built around `hlstats_Events_*` tables with a
  config-driven column set) — this is a standalone table with a direct
  per-event `INSERT`, matching how the `KTP_MATCH_*` markers and
  `frag_context` are already handled rather than the stock event tables. If
  per-event `INSERT` volume ever proves a real cost at fleet scale, it can be
  batched later — flagged as a known simplification, not assumed fine.

- **Frag context for HLStatsX** (`ktp_stats_capture.inc`, `stats_logging.sma`
  1.12.0 -> 1.13.0). Every kill now carries killer/victim prone state
  (`dod_get_pronestate`), scope state (tracked live from the `dod_client_scope`
  forward — DODX has no getter), and clip/ammo (`dod_get_user_weapon`) for
  both participants, plus headshot.

  This **retires** `stats_logging.sma`'s old dedicated `headshot_kill` marker
  (headshot-only, its own log line) in favour of a single `frag_context`
  marker fired on every kill. Both use the identical technique — buffer a
  marker after the kill, daemon flushes and UPDATEs the just-inserted Frags
  row by `(killerId, victimId, weapon)` — so this is one queued line and one
  daemon UPDATE per kill instead of two, not a parallel mechanism. No TK
  exclusion, matching the marker it replaces, which fired on any headshot
  regardless of TK.

  Clip/ammo reflect the participant's **current** weapon at the moment of the
  kill line, not necessarily the weapon that scored it (that's `wpnindex`,
  read separately) — verified live: a grenade kill's `k_clip`/`k_ammo` showed
  real rifle values because the killer had already switched back by the time
  `client_death` fired. Land as `-1 -1` only if the read fails (in practice, a
  narrow disconnect race), matching the pattern positions already established
  of omitting rather than fabricating a reading. **Not** a melee/grenade
  indicator — a knife kill returns real `0 0` from the engine, confirmed live,
  which is a different thing from `-1 -1` and must not be conflated with it.
  Prone state is stored raw (0 standing, 1 going prone/MG teardown, 2 setting
  up an MG while down), not collapsed to a bool.

  Needs matching `hlstats_Events_Frags` columns and a daemon handler for the
  new `frag_context` line, shipped alongside in KTPHLStatsX. The old
  `headshot_kill` daemon branch is left in place as dead code (harmless) —
  nothing emits that line anymore, but nothing needs it removed either.

  **Upstream-file edit**, flagged per the fork-delta rule: `stats_logging.sma`'s
  `client_death` now does nothing but dispatch into `ksc_on_death`. Behaviour
  for assists and cap-break candidate queuing is unchanged; the removed code
  is exactly the old headshot-only block, folded into the new marker.

- **`dodx_get_score_tick_time()` / `dodx_get_score_tick_period()` — the territorial scoring clock.**
  DoD awards periodic team points for holding control points from the map's single
  `dod_control_point_master`, on that entity's own clock. **The DoD client shows this nowhere** —
  not the countdown, not the amount — so it is the one piece of live match state a broadcast
  overlay cannot obtain by watching the screen. The natives read
  `CControlPointMaster::m_fGivePointsTime` (absolute gametime of the next award) and
  `m_iGivePointsDelay` (nominal period), gated on `m_bActive`.

  Closed-loop counterpart to `dodx_get_round_time`, and added for the same reason: without it a
  consumer can only infer the phase by watching the score move, which costs a full lock-on period
  at every half start **and again after every round restart**, because a restart rebases the
  master's clock. Measured on a recorded 12MAN (`1777342963-NY1`, `dod_thunder2`): the observed
  award spacing is a rock-stable **30.50s** against a delay of 30 — the master only awards on its
  own 0.5s think — and an open-loop estimator anchored on observed awards is blind for ~130s at
  each half start and ~95s after a restart, about 15% of a match.

  `m_iGivePointsDelay` is therefore documented as the **nominal** period, not a phase: an
  estimator that extrapolates from the cvar drifts 0.5s per tick.

  No gamedata change: `entities.games/dod/offsets-ccontrolpointmaster.txt` already shipped these
  three members and is already registered in `master.games.txt`. Nothing in DODX referenced
  `CControlPointMaster` before this. **Unlike the `CDoDTeamPlay` members these offsets differ by
  platform** (windows 420/424/416 vs linux 436/440/432), so they resolve through
  `GetOffsetByClass` and are never hardcoded; both natives return `-1` on every failure path
  (no master entity — e.g. a pure objective map — offsets unresolved, master inactive, or an
  implausible read) rather than a fabricated clock.

  The master edict is found with `FindEntityByClassname` (`pfnFindEntityByString`, the
  extension-mode-safe walk — `pfnPEntityOfEntIndex` hangs during `OnPluginsLoaded` there), cached
  per map, cleared in `DODX_OnSV_ActivateServer` alongside the other per-map resets, and
  revalidated by `free`/`pvPrivateData`/classname on every read so a recycled edict slot cannot be
  mistaken for the master.

  **Additive to the `.inc`** — existing plugins compile unchanged; a plugin wanting these natives
  must be rebuilt against this include set.

### Changed
- **DODX CP-init diagnostic (`DODX_DEBUG_CP_INIT`) now logs `flag_id` and fires even when the
  reorder short-circuits.** Previously it sat *inside* the `bspCount == mObjects.count` gate, so on
  exactly the maps worth investigating — duplicate `point_index`, pseudo-CP count mismatch — it
  printed nothing. It now runs before the gate, records the gate's own decision, logs the
  DLL-assigned `flag_id` per scanned entity, and dumps the **full** BSP set rather than the
  point_index-filtered view (an entry dropped for a missing index is what a master/slave collapse
  looks like, so hiding it defeats the purpose).

  **No version bump: the shipped binary is unchanged.** The block is compile-time-gated and absent
  from a default build — verified by preprocessing both ways (`CP scan:` reachable 3× with
  `-DDODX_DEBUG_CP_INIT=1`, **0×** without). Enable with `-DDODX_DEBUG_CP_INIT=1`; costs ~25 log
  lines per map load, which is why it stays off in production.

  Warning set identical to master at `-m32 -O2 -Wall -Wextra` in all three builds (master baseline,
  ported-plain, ported-with-define): 46 warnings, byte-identical. Supersedes the parked
  `wip/dodx-cp-init-issue5` branch, which could no longer be merged — PR #9 renamed
  `DODX_ReadBSPPointIndices` to `DODX_ReadBSPControlPoints`, and a textually clean merge produced a
  loop iterating an array nothing populated.

## [2.7.29] - 2026-08-15

DODX-only delta over 2.7.27. **The `.inc` changed** — one native added
(`dodx_get_grenade_ammo_index`) and `dodx_get_grenade_ammo`'s failure return changed from 0 to -1
for a bad argument, so a plugin that wants either must be rebuilt against this include set.
Numbered 2.7.29 rather than 2.7.28 because 2.7.28 is already claimed by the
`tier2/weapon-fire-aim-error` cut, which was already live on the fleet by then; reusing it would put
two different binaries behind one version.

⚠️ **Ordering: the module must activate no later than any plugin recompiled against this include
set.** A plugin calling `dodx_get_grenade_ammo_index` fails to load against the fleet's live dodx
2.7.28 (`fca6648909887e6298e1b81e8679002f`) — natives are resolved at load, and a missing one is a
load failure, not a degraded mode.
Both are `.new`-swapped at the same 03:00 restart, so this is orderable; it just has to be deliberate.

🔻 **RETIRED — do not deploy `863f81f79380225afd83b6bd82a1438e`.** It was built 2026-08-15 from
`de4579c9`, this branch alone, so it carries no `dodx_get_shot_geom`. Live KTPMatchHandler calls
that native unconditionally and natives resolve at load, so the artifact is a plugin **load
failure** on 24/24. The work in this section ships in **2.7.31** instead, on a base that has both
halves.
⚠️ **Do not rebuild to re-verify** — AMXX bakes a per-minute build timestamp, so a rebuild churns this
md5. Verify by this md5, never by the banner.

> Core source is unchanged, but the core BINARY is not identical — `product.version` feeds
> `support/generate_headers.py`, so the version bump alone changes `ktpamx_i386.so` (this build:
> `0863fd7922af17ce01fe6c950a4ae23d`). Only the DODX artifact is meant to ship here.
>
> The `DODX_DEBUG_CP_INIT` diagnostic still under [Unreleased] rides along in source only — it is
> compile-time-gated and absent from this build.

### Fixed
- **The grenade natives were addressing the wrong memory, and the reason was the array base, not the
  ammo index.** `dodx_set_grenade_ammo`, `dodx_get_grenade_ammo` and `dodx_strip_grenade` each
  touched three int-offsets per grenade. Read against the shipped `dod_i386.so`
  (md5 `4f4727b2390d3a0ed6f5ad862dd6d4be`, confirmed identical on **24/24** fleet instances):

  - `CBasePlayer::AmmoInventory` indexes `m_rgAmmo` at byte `0x474` = **int 285** = 280 + 5, and
    `SendAmmoUpdate` pairs it with `m_rgAmmoLast` at `0x4F4` = int 317. The old code's base was
    `280 + g_iLinuxPdataOffsetAdjust` with the adjust **defaulting to 4** — one int low, so a write
    meant for grenade slot 9 landed on slot **8** and a write meant for 11 landed on **10**. That
    single off-by-one is the fleet-wide grenade failure. The base is now a measured constant;
    `dodx.ini pdata_offset` survives as an override for a future DoD build.
  - The **third** offset (base 59/61) has no ammo-indexed array anywhere near it in that DLL, so the
    getter had been reading an unrelated field on *every* map. It is no longer written or read.
  - `m_rgAmmoLast` is no longer written either. `SendAmmoUpdate` diffs the pair every frame and emits
    the client's `AmmoX` from the difference, so writing both was suppressing the DLL's own HUD
    update — which is why a manual `dodx_send_ammox` was needed at all.

  🔻 **The premise this work was scoped on — [issue #15](https://github.com/afraznein/KTPAMXX/issues/15),
  "the ammo index is map-dependent" — is FALSE for DoD, and it matters that it is written down.** The
  general GoldSrc mechanism is real (`AddAmmoNameToAmmoRegistry` numbers ammo types in precache
  order), but DoD's `W_Precache()` is straight-line: it `memset`s `AmmoInfoArray`, zeroes
  `giAmmoIndex`, then makes **31 unconditional** `UTIL_PrecacheOtherWeapon` calls covering every
  nationality regardless of map, with its only branch far downstream on a non-weapon entity. So the
  registry is invariant by construction. Measured, not argued: `AmmoInfoArray` read out of six
  freshly-launched servers — `dod_anzio` (US allies) and `dod_harrington` (British allies) among them,
  map identity confirmed by console `status`, not assumed — gives `ammo_agrens` = **9**,
  `ammo_ggrens` = **11**, `giAmmoIndex` = 13 on all six. The hardcoded 9 and 11 were right all along.
  ⚠️ The differential "anzio 62 / harrington 64" reading that founded #15 came from
  `dodx_debug_dump_ammo`, which scanned ints **0-175** — a window that cannot reach `m_rgAmmo` at 285.
  It was matching unrelated fields that happened to hold 1-10.

  **The index is still resolved at runtime, deliberately.** Nothing now depends on the constant being
  right: DODX reads the live slot from the DLL's own `WeaponList` (field 0 is `GetAmmoIndex(pszAmmo1)`,
  field 6 the weapon id) and, independently, from the slot a successful `dodx_give_grenade` pickup
  credits. The registry is cleared on every `SV_ActivateServer`, `ServerDeactivate` and on the
  PreThink last-resort recovery path, and falls back to the fixed-order default until a reading
  arrives, so an unresolved slot can never gate the natives off. A reading that contradicts the
  default logs once per map — the tripwire the constants never had.

- **`dodx_give_grenade(DODW_MILLS_BOMB)` could never succeed.** It asked `CREATE_NAMED_ENTITY` for
  `weapon_mills_bomb`, which the DLL does not link — the Mills bomb is `weapon_handgrenade` with a
  British model. Every give on a British-allies map failed at the first branch and returned 0.

- **`dodx.ini score_deaths_offset` was unreachable once `pdata_offset` was set.** Both overrides sat
  inside a guard keyed on the pdata one. The config read is now latched on its own.

- **`Client_WeaponList` cannot be desynchronised by a map change.** `DODX_OnMsgBegin` bails without
  resetting `mState` while the server is inactive, and the core runs the per-field handlers anyway,
  so the new handler checks `g_bServerActive` itself rather than trusting the field counter.

### Removed
- **The `pdata_offset` auto-detector** (`DODX_DetectPdataOffset`, `DODX_PdataWriteBoth`). It chose
  between base +4 and +5 by scoring which one held a value between 1 and 10 **at a hardcoded ammo
  index** — so it could confirm either answer, and its write-to-both phase corrupted whichever base
  was wrong. Nothing replaces it: the base is measured.

### Added
- **`dodx_get_grenade_ammo_index(grenade_type)`** — the ammo slot in use for that grenade, so callers
  sending their own `AmmoX` take it from the game DLL instead of repeating a literal.
  `KTPGrenadeLoadout` (`AMMOSLOT_HANDGRENADE`/`AMMOSLOT_STICKGRENADE`) and `KTPPracticeMode` both
  still pass literals and should move onto this native in their own cuts — with the DLL now emitting
  its own correct `AmmoX`, a plugin's extra one is a client-side desync on whatever ammo type owns
  that slot, and it will not self-correct until that type genuinely changes.

### Changed
- **`dodx_debug_dump_ammo` now dumps the resolved grenade slots and the player's non-zero `m_rgAmmo`
  entries.** It used to scan ints 0-175 for any value between 1 and 10 — see above for what that
  cost.
- `dodx_get_grenade_ammo` returns **-1** rather than 0 on a bad argument, so an empty player is
  distinguishable from a failed call.

## [2.7.28] - 2026-08-11

DODX-only delta over 2.7.27. **The `.inc` DID change** (three natives added) — additive only, so
existing plugins compile unchanged, but a plugin wanting the new natives must be rebuilt against this
include set. **This cut also registers a new engine hookchain**, `SV_CreatePacketEntities` — the first
addition to DODX's hook list since `SV_ActivateServer`.

**Shipping artifact — `dodx_ktp_i386.so` md5 `181e1ad1c387196191dc50bc90507810`** (built 2026-08-11
from `d76104f7`, `build_linux.sh`, GLIBC 2.35 / Ubuntu 22.04). Natives verified present in the
binary rather than inferred from "build succeeded", with `dodx_get_aim_stats` as a positive
control and both `dodx_get_trigger_stats` (2.5, header-only by design) and a nonsense name as
negative controls — a probe answering the same way for everything is broken, not informative.
⚠️ **Do not rebuild to re-verify** — a rebuild churns the md5 and you would stage a binary nobody
reviewed. Verify by md5, never by the banner.

🔻 **THE FLEET DOES NOT RUN `181e1ad1…` — corrected 2026-08-16.** That build is on **0 of 24**
instances. The 2.7.28 artifact that actually shipped is **`fca6648909887e6298e1b81e8679002f`**, built
from **`ef6e9fa5`** — four commits past the `d76104f7` pinned above, the delta being Jimmy's PR #16
(`dodx_get_score_tick_time`, two commits) plus a `KTP_NO_STAGE` honour in `build_linux.sh` and the
changelog pin itself. Established by ancestry — `git merge-base --is-ancestor d76104f7 ef6e9fa5`
succeeds while the reverse fails, so the probe discriminates — and by fleet md5 on 24/24. The pin
above is a superseded pre-merge build: **do not deploy it, and do not "correct" the live hash to
match this section.**

> **Core source is unchanged, but the core BINARY is not identical** — `product.version` feeds
> `support/generate_headers.py`, so the version bump alone changes `ktpamx_i386.so`. Only the DODX
> artifact is meant to ship here; the core is a byproduct, exactly as in the 2.7.23, 2.7.26 and
> 2.7.27 DODX-only cuts.

⚠️ **A consumer plugin calling the new natives is hard-coupled to this module and must ship in the
same restart.** An unresolved native sets `ps_bad_load` (`amxmodx/CPlugin.cpp:407-420`) unless the
plugin installs a native filter — so a plugin built against this include set, landing on a server
still running 2.7.27, does not degrade: it fails to load **entirely**.

### Added
- **Per-shot aim geometry** (`dodx_get_shot_geom`) — blind audit tier 2.3. Captures the geometry of a
  shot at the bullet's own `TraceLine`, inside the lag-compensation window, and reports angular error
  to target centre, range, target bearing rate, the averaging gap, hitgroup, and the ray's start
  offset from the eye.

  **Sensor, not detector** — no threshold, no ratio, no conclusion. This repository is public, so a
  threshold compiled in here is a published one. Range and bearing rate ship as covariates rather
  than folded into a scalar, because reducing them in this layer would bake a judgement into a public
  file.

  **The capture point is forced.** The bullet trace runs inside `SV_SetupMove`/`SV_RestoreMove`, so
  enemy origins are the positions the shooter actually saw. `dod_client_weapon_fire` fires *outside*
  that window, off the CurWeapon clip-decrement path, by which time the world is restored and the
  geometry is gone. So the trace captures and the forward only reads.

  **The pairing guard is a per-player usercmd ordinal, not a gametime compare.** Equality on
  `gpGlobals->time` fails in both directions: it rejects every real shot (trace time and read time are
  one usercmd apart), and any tolerance wide enough to fix that re-admits the aliasing it exists to
  prevent. On top of the ordinal the read is destructive, capture is first-wins within a cmd, and the
  reader must present a matching weapon id. Every guard failure returns 0 meaning record-NULL — never
  a substitute value, because a stale sample here is fabricated evidence against a real person.

  ⚠️ **Residual, stated rather than implied:** a shooter-owned player-hitting trace issued by the game
  DLL between the PreThink hook body and PostThink (player Think, or a touch handler under
  `SV_Impact`) can **displace** the bullet's own capture, and in a cmd where the bullet hit nobody it
  can fill the gap. `dod.so` is closed source so the class cannot be enumerated; vanilla HLSDK has
  none on these paths. The real fix is an `SV_PlayerRunPostThink` hookchain in KTP-ReHLDS. Until a
  consumer has correlated these samples against the independent `client_damage` hit stream, treat
  `err_udeg` as possibly describing a non-bullet ray.

- **Aim-vs-transmission counters** (`dodx_get_aim_vis_stats`, `dodx_reset_aim_vis_stats`) — tier 2.7.
  When a player's own aim trace lands on a live enemy, one sample per usercmd asks whether that enemy
  was in **any** entity pack the server sent that player within a window of the engine's default
  interpolation depth plus the player's measured ping.

  Fed by a new `SV_CreatePacketEntities` hook — one step downstream of the game DLL's `AddToFullPack`
  verdicts, so "recorded here" and "transmitted to that client" are the same statement. A
  last-packed-time table keeps the query O(1), so high ping does not become a stricter check. Reading
  `client_t::frames` directly was rejected: `engine_strucs.h` pins `NET_MAX_PAYLOAD` at 3990 while this
  fork builds `netchan_t` with 65536, so every `client_t` field after `netchan` sits at the wrong
  offset through that mirror.

  **One direction only.** "Not packed" means the client had nothing to render. "Packed" means nothing
  about visibility — PVS is leaf-based and generous, and entities stay packed while fully occluded. A
  consumer reading packed-within-window as "legitimately seen" is measuring map topology.

  **Unknown is a third state, not a default.** Fresh map, fresh connect, dead recorder or a clock
  boundary all count as unknown rather than folding into either side; the recorder's live flag ships
  with the counters so a consumer can tell "nothing suspicious" from "nothing recorded". Bot shooters
  are excluded entirely — they receive no entity packets, so every such sample would be fabricated by
  construction.

  Both sensors reset on connect, disconnect and map change. The disconnect path also clears every
  *other* player's sighting baseline and pack row pointing at the leaving slot, so the next occupant
  cannot inherit a bearing rate computed between two different people.

## [2.7.27] - 2026-08-10

DODX-only delta over 2.7.26. **The `.inc` DID change** (three natives added), unlike 2.7.26 — additive
only, so existing plugins compile unchanged, but a plugin wanting the new natives must be rebuilt
against this include set.

**Shipping artifact — `dodx_ktp_i386.so` md5 `2574fdbf17aec899599bf188c9230137`** (built 2026-08-10 from `784628f6`,
`build_linux.sh`, GLIBC 2.35 / Ubuntu 22.04).
⚠️ **Do not rebuild to re-verify** — AMXX bakes a per-minute build timestamp, so a rebuild churns this
md5 and you would stage a binary nobody reviewed. Verify by this md5, never by the banner.

> **Core source is unchanged, but the core BINARY is not identical** — `product.version` feeds
> `support/generate_headers.py`, so the version bump alone changes `ktpamx_i386.so` (this build:
> `d177f473af7f41d9a54eba7309eac41e`). Only the DODX artifact is meant to ship here; the core is a byproduct, exactly as in the
> 2.7.23 and 2.7.26 DODX-only cuts.

### Added
- **Per-usercmd aim and ground-contact sampling, with natives to read it** (`dodx_get_aim_stats`,
  `dodx_get_aim_window`, `dodx_reset_aim_stats`). Fed from the `SV_PlayerRunPreThink` hook DODX
  already registers, so no new hook and no engine change.

  **It is a sensor, not a detector.** It reports the geometry of sustained-fire aim motion — window
  duration, pitch slope, residual about a fitted line, sample count — and of ground contact. It holds
  no threshold and reaches no conclusion. That split is deliberate: this repository is public, so a
  threshold compiled in here is a published threshold, and a published threshold is one a reader can
  sit just outside. Keep the judgement in the consumer.

  **Streaming, not buffered.** The offline reference this derives from buffers every frame of a fire
  window and fits at the end. That is fine offline and wrong in the game frame: this runs on a live
  fleet at up to `sv_maxcmdrate 500` per player. A least-squares line needs only five running sums, so
  the fit is exact with O(1) work and fixed memory — no buffer, no allocation, no I/O. The
  entloop/CLog `fopen` incident is the precedent for what per-frame work must never do.

  Three details the maths forces, each a silent wrong answer if missed:
  - A window ends at its last *attacking* sample, so bridged non-attack samples are held (at most
    `GAP_BRIDGE`) and folded in only once a later attack confirms the bridge. Otherwise a trailing
    bridge lengthens every window.
  - The residual is clamped at zero. Catastrophic cancellation can drive it slightly negative on a
    near-perfect fit — precisely the case worth reporting — so a NaN there would drop the most
    interesting windows.
  - Retained windows are kept by smallest residual in a fixed slot set, so memory is constant however
    long a player stays connected.

  Counters reset in `Disconnect()` as well as `Init()`, because `Init()` is skipped for a slot that
  already has a `pEdict` — the same trap the `g_observedDeaths` reset below it documents. Without it a
  mid-map substitute is measured on the leaver's aim.

  Sampling runs *before* the `isModuleActive()` gate: those pauses are round-freeze and
  `dodstats_pause`, and truncating a burst at one would score it as a short window rather than no
  window.

### Review fixes (`ktp-code-review`, 2026-08-10 — this cut was NOT-APPROVED on first pass)
- **Sampling is now gated on the player being alive and in play.** Dead players and spectators keep
  sending usercmds, and in DoD `+attack` is the spectator *"next player"* bind — so a spectator
  panning smoothly produced the straightest aim trace on the server, from someone not shooting at
  anything. Combined with the old retain-by-smallest-residual rule, those artifacts systematically
  evicted real bursts.
- **Windows are retained by LONGEST DURATION, not smallest residual.** Duration carries no detection
  meaning, so it cannot be gamed toward, and it removes two real biases: the minimum residual is an
  extreme-value statistic that runs lower for a player who simply fires more, and any smooth
  non-combat pan could take every slot.
- **Ground contact is measured in milliseconds, not usercmds.** A usercmd count is a function of the
  client's own `cl_cmdrate` — two commands is 20 ms at rate 100 and 4 ms at rate 500 — so a fully
  cvar-compliant player could move the signal with a legal setting. The old comment claimed the count
  made it tickrate-independent; it did the opposite.
- **Recording bounds relaxed to structural minimums** (`MIN_FRAMES` 10→3, `MIN_DUR` 0.40→0.05). The
  previous values were a published invisibility floor a reader could sit under. What remains is the
  algebraic requirement for a residual to exist at all; the real gate belongs to the consumer.
- **A calibrated residual band was named in a comment and has been removed.** This repository is
  public, and this cut's own message says a threshold here is a published threshold — the constants
  were pulled out but the number survived in prose.
- **`dodx_reset_aim_stats` preserves the in-progress window.** Both the native and the include justify
  excluding it on the grounds that it will be reported when it closes; the reset was discarding it,
  making that promise false and losing every burst straddling a flush.
- Window time is accumulated relative to the window's first sample, keeping the sums in the range
  where the float cast of `svtimebase` is still exact as map uptime grows.

### Second review pass (`ktp-code-review`, 2026-08-10 — the first round of fixes introduced two new Criticals)
- **The ground-contact reset was fabricating landings and shortening real contacts.** `onGroundPrev`
  was a bool doing duty as a tri-state: `false` meant both *"was airborne"* and *"have not looked
  yet"*, so every counter reset and every respawn produced a phantom landing, and re-anchoring the
  contact clock turned a 25-second stand on a flag into a ~176 ms contact — a fabricated value in the
  detection direction that nothing downstream could distinguish from a real hop. Now `groundKnown`
  separates the two states and `contactTimed` marks a contact whose *start* was actually witnessed;
  a contact we did not see begin reports no duration rather than a wrong one. **`ResetCounters()` no
  longer touches in-flight tracking at all** — a contact straddling a flush is reported once, when it
  ends, with its true extent, exactly as an open fire window already was.
- **The alive gate no longer scores death-truncated windows.** It called `CloseWindow()`, so a player
  killed mid-spray scored a window — inflating `windowsScored`, the denominator a consumer needs, by a
  quantity correlated with deaths rather than aim. It now discards.
- **The spectator gate no longer rests on an unverifiable assumption.** `IsAlive()` alone depended on
  what closed-source `dod.so` does to a spectator's `deadflag`/`health`; an explicit team check (1 and
  2 play, 3 spectates) makes it independent of that. Retention by duration would not have saved it —
  a spectator pan is *long*.
- **The burst bridge is milliseconds, not usercmds** — the same defect fixed for ground contact and
  left behind for the bridge. Two commands is 20 ms at `cl_cmdrate` 100 and 4 ms at 500, so identical
  sprays split differently per player, and a script could chop its own windows by releasing on a
  chosen cadence.
- **`KEEP_WINDOWS` 8 → 16.** Relaxing `MIN_DUR` made the retained set a far more extreme order
  statistic; 16 lets a consumer compute a *proportion* rather than read an extreme, which is the
  property that makes `ClickCadenceAnalyzer` the model to follow. It does not remove the bias — this
  is top-k at any k — which is why `windowsScored` ships alongside.
- **Corrected a comment that claimed a precision problem was solved.** Accumulating time relative to
  the window start improves conditioning only; the float cast happens upstream in the engine, so the
  lost mantissa bits are gone before this code sees them.

### Third review pass (`ktp-code-review`, 2026-08-10)
- **A fire window could span a delivery gap, and retention had started selecting for it.** The bridge
  was only evaluated when a non-attacking sample arrived; the attacking path was unconditional, so if
  usercmds stopped and the next to arrive still had `+attack`, the window absorbed the outage. A
  `.tech` pause gates `SV_RunCmd` entirely — 300 s of budget per team — so a held trigger across one
  produced a single window minutes long, and packet loss did the same over shorter spans. Latent
  before; **selective** once retention moved to longest duration, because the artefact is carried by
  the retention key itself, so those windows displaced genuine bursts and the retained set began
  describing connection quality rather than trigger discipline. Continuity is now decided once,
  before both branches.
- **The continuity guard has a lower bound.** `svtimebase` is re-anchored per packet, so the delta can
  step backward — and an unguarded `delta <= BRIDGE_MS` is satisfied by *every* negative value however
  large.
- **Ground touches are counted at contact END**, so a touch and its duration always land in the same
  flush interval. Counting at start split them whenever a contact straddled a flush, and any per-touch
  figure a consumer derived was silently combining two populations.

### Fourth review pass (`ktp-code-review`, 2026-08-10)
- **The continuity bound was doing two jobs and was wrong for the second.** 20 ms is a generous
  trigger release; it is also two frames at 100 fps. Sample spacing is the client's **frame** time
  (`SV_RunCmd` advances `svtimebase` by `ucmd->msec`, one run per client frame), not its `cl_cmdrate`,
  and `KTPCvarChecker` permits `fps_max` down to **60** — a 16.7 ms frame, 3.3 ms from tripping on
  ordinary jitter. Identical sprays fragmented for the lower-fps player, and since retention keeps the
  longest window the confound landed on the retention key itself; below ~50 fps a player never reached
  `MIN_FRAMES` at all. Introduced by the previous commit, which moved the time test onto the attacking
  path where frame pacing could reach it. Now two constants: `RELEASE_MS` 20 and `CONTINUITY_MS` 150.
- **Corrected this project's own claim that a `.tech` pause gates `SV_RunCmd`.** It does not — the
  engine zeroes `msec` and `buttons` and runs the command anyway. `msec = 0` freezes `svtimebase`, so
  **no elapsed-time guard can trip during a pause** and every command lands in the bridge, which makes
  `GAP_SLOTS` the only thing that closes a window there. It had been commented as margin over
  `cl_cmdrate`, i.e. as removable. It is load-bearing.
- **`MAX_WINDOW_S` bounds a window nothing else closes.** A player idling with fire held while alive
  accumulated one window for the entire map — which also overflows the fixed-width `dur_ms`/`n` fields
  the consumer renders, malforming the batch silently.
- Documented three contracts a consumer cannot infer: a burst split by a delivery gap is reported as
  several unreassemblable windows; `dur` is trigger-**held** time, not firing time; and a ground
  contact interrupted by death is never completed and never counted.

### Fifth review pass — ✅ APPROVED (`ktp-code-review`, 2026-08-10)
Verdict: clean, stage it. `CONTINUITY_MS 150` was confirmed to have a **provable 3× margin**, and for
a better reason than the one it was chosen for: `SV_RunCmd` recursively halves any `msec > 50`, so
**every** terminal call advances `svtimebase` by at most 50 ms regardless of how badly a client
hitched. A 200 ms stall arrives as four ~50 ms samples, not one 200 ms gap — so no *legal* inter-sample
spacing can approach the bound, and `fps_max` is irrelevant to the ceiling.

Two couplings recorded rather than changed, both previously invisible:
- **`MAX_WINDOW_S` equals the consumer's `WEAPON_FLUSH_INTERVAL`, and that is load-bearing.** A flush
  clears `keptCount`, so while they are equal a trigger-holder yields at most one clamped window per
  interval — 1 of 16 slots — instead of crowding the retained set. Move either independently and that
  ratio changes.
- **Two quantities are irreducibly client-influenced.** The release tolerance is evaluated only at
  sample times, so its real resolution is the client's frame interval: an identical trigger release can
  split one player's burst and bridge another's, by about a frame. It runs *opposite* to the frame-rate
  defect fixed above, so the two partially cancel rather than compound. And the time axis is
  client-declared within a packet while `n` is frames delivered — `n` is comparable across players only
  as `n/dur`. Both are now stated in `dodx.inc` so a reader stops hunting for a fix that does not exist
  at this layer.

`MAX_WINDOW_S` also retroactively closed the previous round's latent digit-width warning: `dur_ms` ≤
30000 and `n` ≤ 15000 at `sv_maxcmdrate 500` are both inside the consumer's field assumptions, which
are now enforced rather than assumed.

## [2.7.26] - 2026-08-08

DODX-only delta over 2.7.25. Contributed as [#9](https://github.com/afraznein/KTPAMXX/pull/9) by
JimmyLockhart65616 and rebased onto master here. No `.inc` change, so no dependent plugin needs
recompiling.

**Shipping artifact — `dodx_ktp_i386.so` md5 `717ad410745be0e1e33b9885658b0d38`** (built 2026-08-08
from `de832cc0`, `build_linux.sh`, GLIBC 2.35 / Ubuntu 22.04).
*(Built pre-merge on the rebase branch as `da12e368`; that commit landed on master as
`de832cc0` via #9. The source is byte-identical — `moduleconfig.cpp` md5
`5e405ca3f665c68567a873632deaa555` on both — so the artifact stands and was NOT rebuilt, which
would only have churned the baked build stamp.)*
*(Supersedes `c2975aedf0cc8da640efd1af2b791b3a` from `3bd51b2d` — the source changed after that
build, so this is a required rebuild, not a re-verification of the same tree.)*
⚠️ **Do not rebuild to re-verify** — AMXX bakes a per-minute build timestamp, so a rebuild churns
this md5 and you would stage a binary nobody reviewed. Verify by this md5, never by the banner.

> **Core source is unchanged, but the core BINARY is not identical** — `product.version` feeds
> `support/generate_headers.py`, so the version bump alone changes `ktpamx_i386.so` (this build:
> `80decf574c51bbabb1aa327cb5f0f0fd`). Only the DODX artifact is meant to ship here; the core is a
> byproduct of the build, exactly as in the 2.7.23 DODX-only cut. The only source files that differ
> from 2.7.25 are `modules/dod/dodx/moduleconfig.cpp`, `CHANGELOG.md` and `product.version`.

> **Includes everything in 2.7.25, which never shipped.** 2.7.25 was cut and review-corrected but no
> fleet instance ever ran it — the fleet is still on 2.7.24 (`d599452d…`) with nothing staged. This
> is a new version rather than an amendment to that entry so the reviewed artifact and the shipped
> artifact stay the same thing; folding a later contribution into an already-reviewed cut is how
> "2.7.25" would come to mean two different binaries.

> **No upstream-file edits in this cut.** The only file touched is
> `modules/dod/dodx/moduleconfig.cpp`, which is KTP-owned.

### Fixed

#### dodx: control points reported neutral for a map's whole lifetime when the map starts them owned

In extension mode a CP's owner is seeded from `cpd.owner`, a pdata field that reads **0 for every
CP**, and `mObjects[].owner` is thereafter corrected only by `Client_SetObj` — which the game DLL
sends only when a flag actually changes hands. So on any map whose flags start owned, every consumer
read neutral from map load until the flag was first captured. Affects `dod_donner`, `dod_kalt`,
`dod_flash` and `dod_saints2_*` in the league pool, and is why the KTP HUD overlay showed an
all-neutral flag bar.

> 🔻 **Scope corrected during review.** The contributed change claimed *"a round restart does not
> heal it"*, i.e. that the whole map lifetime was affected. It doesn't: the engine resets every CP to
> its default at a round restart and dodx replays that as a `dod_control_point_captured` cascade —
> `KTPHudObserver.sma:243` and `:2268` document it and name these maps specifically — so `owner`
> self-heals at the first restart. The genuine gap is **map load → first round restart**, which is
> the whole first round, so this still matters exactly where a match is decided. Recorded because the
> overstated version was in the code comments and would have outlived the PR.

`point_default_owner` is now read from the BSP entity lump and used to seed both `default_owner` and
`owner`, matched to the scanned entities by origin — the same identifier the existing `point_index`
reorder uses, since `targetname` is empty on many maps. Seeding happens before any reorder, and the
reorder moves whole `objinfo_t` structs, so the values travel with their CP either way.

- **The BSP parser now returns every `dod_control_point`, not only the indexed ones**, because the
  ownership seed matches by origin and has to see unindexed entities too. The reorder's input is
  unchanged: it keys off the new `*outWithIndex` (the indexed subset), never the return value.
- **Origin matches are consumed one-to-one.** Without that the match is many-to-one and silently
  first-wins, so two CPs stacked in z — or two entities that both fell back to `(0,0,0)` because the
  key was absent — would take the same BSP entry with no diagnostic. Unmatched CPs are logged: a
  failed match is otherwise indistinguishable from a genuinely neutral map, because `owner` just
  stays at the pdata read of 0, i.e. it looks fixed and silently isn't.
- **`point_default_owner` is clamped to 0..2 at the parse site.** Out of range is not a crash —
  `MSG_WriteByte` casts without a range error — but a nonsense value would truncate to something
  plausible on its way to Pawn (`CP_owner` / `CP_default_owner`), and a public fork should not
  propagate it.
- `BSP_MAX_CPS` replaces the repeated literal `12` now that a parallel `bool[]` indexes the same
  range as `bspAll`/`bspCPs`: widening one array and not the others would be a stack overwrite rather
  than a compile error. It deliberately does **not** cover `sortedObj[]`/`used[]`, which are bounded
  by `mObjects.count` — i.e. by `objinfo_t obj[12]` in `dodx.h` — so *shrinking* the constant would
  overflow them. A `static_assert` pins that invariant.

Diagnostics tightened in the same pass, all on paths that previously failed quietly:

- **An unreadable BSP no longer reads as bad map data.** It reached the "NONE carried a usable
  `point_index`" warning, which blamed the map; the count parsed from the BSP is now printed, so `0`
  identifies the real cause. That path also made every CP log its own "no default_owner match" line,
  burying the loader's single line saying why — the seed loop is skipped when nothing parsed.
- **The out-of-range clamp now logs.** It silently produced neutral, turning a map bug into
  invisible behaviour.
- **`default_owner` restored to the final CP dump** — the one field that distinguishes "seeded from
  the BSP" from "read 0 out of pdata" in a live log.
- **A short read on the BSP version field said the wrong thing.** `fread(...) != 1 || version != 30`
  folded two failures into one message, so a truncated file was reported as an invalid *version*
  number. Split into separate branches. (Contributed on #9 as `1c3f7e03` and ported here; the
  uninitialised-`version` half of his fix did not apply, since master already zero-initialised it.)
- **The entity-lump `malloc` failure was the only exit from the reader with no log**, so CP init
  fell back to the pdata read with no trace — indistinguishable from a map that has no defaults.
- `totalDCP` dropped: it counted every CP while `cpCount` counted the indexed ones, but the parser
  now stores every CP, so the two increment on the same branch and cannot diverge.

⚠️ **This does not fix the three maps that reorder.** `dod_escape`, `dod_jagd` and `dod_kraftstoff`
are the only 3 of 18 pool maps observed to emit a full `newCount=N` InitObj, and there the rebuild in
`Client_InitObj` takes `default_owner`/`owner` straight off message field 3 — which arrives as **0** —
so the reorder wipes the seed within about a second of map load rather than restoring it. On those
maps this change is a no-op and the flags read exactly as they did before. That is a separate defect
in a different function, filed rather than folded in here; it pairs with the
`g_cpOrderingFinalized`-never-reset mechanism in
[#10](https://github.com/afraznein/KTPAMXX/issues/10). On the maps this was written for the seed
survives — verified on `dod_kalt` by a `CP_owner` read ~16 minutes and one client connect after map
load — so it is a permanent fix there, not a window fix.

⚠️ **Plugin-visible contract change — `dod_control_point_captured`.** Seeding `owner` changes both
*when* the forward fires and what it carries: a `SetObj` that merely restates the BSP default is no
longer a transition, so it fires nothing (suppressing a spurious map-start capture), and the first
genuine capture now reports `old_owner=1/2` instead of `0`. `KTPHudObserver` is already written for
this module build and degrades safely on an un-upgraded fleet.
✅ **`KTPScoreTracker` checked against the new semantics and is unaffected** — its
`dod_control_point_captured` handler never reads `old_owner`, and `check_all_cps_owned()` (the
`CP_owner` capout read) is unreachable at map load: its only caller returns unless a real flip
happened inside `CAPOUT_RECOVERY_WINDOW`, and `g_lastCPFlipTime` is reset to `0.0` at match start.
The seed makes that capout check slightly *more* correct, since previously-neutral default-owned
flags now read their real owner.

⚠️ **Behavioural note from the rebase:** the BSP parse moved from `mObjects.count > 1` to
`> 0`, since the ownership seed must run on a single-CP map too. Same number of read sites, one
slightly wider condition, and it runs at map load rather than in the frame loop.

- **Positions on the assist and cap-break lines** (`ktp_stats_capture.inc`).
  DoD has never recorded positional data -- `pos_x/y/z` is NULL on every DoD
  event row. `dodx_get_user_origin` is now read at emit time and attached as the
  `assister_position`/`victim_position` (assists) and `position` (breaks)
  properties.

  **No daemon change needed**: `doEvent_PlayerAction` and
  `doEvent_PlayerPlayerAction` already parse exactly those property names into
  the event row's `pos_*`/`vpos_*` columns -- the capability was there the whole
  time with nothing emitting it. Rounded to integers, and the property is
  omitted entirely (rather than written as `0 0 0`) if the origin read fails, so
  a failure can't masquerade as the map origin.

  This is also what makes the break rows useful later: the `(flag "...")` name
  is discarded by the daemon, so position is how the query layer will work out
  which point a break happened on.

- **Cap-break capture for HLStatsX** (`ktp_stats_capture.inc`). A break --
  killing an enemy standing on a point their team is capturing -- is the only
  way to stop capture progress in DoD, and has never been recorded outside the
  HUD observer. Ports KTPHudObserver's queue-and-confirm detection: a kill on a
  contested point queues a candidate, and a 0.5s zone poll credits it when the
  capping team's in-zone count actually drops. It cannot be decided at kill
  time -- the engine applies the dead player's zone decrement 0.2-2.5s late, and
  the one-shot snapshot that predates the queue caught under 20% of real breaks.

  Simplified vs. the original: this works entirely in dodx objective/area index
  space. KTPHudObserver carries a DLL-index <-> dodx-index remap with hardcoded
  per-map exceptions because it also consumes `dod_control_point_captured`
  (DLL-indexed). Detecting a completed capture from `CA_owning_team` instead
  drops that hook, the remap, and its map-specific special cases entirely.

  Needs an `hlstats_Actions` row (`code='cap_break'`, `for_PlayerActions='1'`),
  shipped alongside in KTPHLStatsX. The `(flag "...")` property on the line is
  log-only for now -- `doEvent_PlayerAction` discards unrecognised properties,
  so which point was broken is not persisted until the break-context phase.

- **Assist capture for HLStatsX** (`plugins/dod/ktp_stats_capture.inc`, new;
  `stats_logging.sma` 1.11.0 -> 1.12.0). DoD assists have never existed in
  HLStatsX: the engine logs no damage events, so the daemon has no way to derive
  them, and `hlstats_Events_PlayerPlayerActions` has sat empty since the table
  was created. This ports the attribution rule already proven in production by
  KTPHudObserver -- a third party who dealt >= 50 enemy damage to the victim
  since their last spawn -- onto a `client_damage` hook here, and emits a
  `triggered "assist" against` line on death for the daemon's existing
  player-vs-player action path to record.

  Requires a matching `hlstats_Actions` seed row (`game='dod'`, `code='assist'`,
  `for_PlayerPlayerActions='1'`) or the daemon parses the line and silently
  drops it -- the same failure mode that lost every LAN capture event. Shipped
  alongside in KTPHLStatsX.

  New capture is self-contained in its own include (shares no state with
  `stats_logging.sma`), buffers on its own ring with a drop-counter rather than
  flushing inline like the stock buffer does -- postthink is the wrong place for
  a synchronous write -- and is gated on a new `ktp_stats_capture` cvar so it can
  be switched off live without a redeploy.

  > **Upstream-file edit**, flagged per the fork-delta rule: `stats_logging.sma`
  > gains the `#include`, five call-outs (init/cfg/end, death, disconnect) and
  > the version bump. No existing logic changed; the assist call is placed ahead
  > of the headshot-only early return so it runs for every death.

## [2.7.25] - 2026-08-08

> **Upstream-file edits in this cut**, flagged per the fork-delta rule. Each is a minimal diff to
> upstream AMX Mod X code, made because the defect lives there: `CForward.cpp/.h` and `CTask.cpp/.h`
> (bool re-entry guards → depth counters), `CMenu.cpp` (dedup returns leaked the caller's forward),
> `CMisc.h` (`CPlayer::Authorize` takes the Steam id so it can be cached), `amxmodx.cpp`
> (`get_user_authid` consults the seizure-replay marker + the `ktp_drop_client` param-count idiom),
> `CCmd.cpp` (`findPrefix` compares case-insensitively, matching `matchCommandLine`), `CForward.cpp`
> a second time (the deferred delete frees directly instead of re-entering the release path), and
> `amxxlog.cpp` (stack-local format buffers, writer-loop simplification, `queued` out-param).
> Everything else is KTP-owned.

### Fixed

- **A seized slot reported the wrong SteamID to disconnect handlers (AX-02).** When a different
  player takes over a timed-out slot from behind the same NAT, AMXX replays the old session's
  disconnect forwards — but the engine has already swapped the incoming player's identity into that
  slot (`sv_main.cpp:2669-2676`, upstream of the hook), so `get_user_authid()` returned the
  NEWCOMER and a handler saving stats by SteamID filed the leaver's under someone else's.
  `CPlayer` now caches the id, taken in `Authorize()` — which takes it as a **parameter** so it
  cannot be cached late or missed: there turned out to be **five** `Authorize()` sites, not three,
  and two surfaced only as compile errors. `get_user_authid` prefers the cache **only** for the
  seized index and **only** while those forwards run, behind an RAII guard. Not a general
  preference — that would return a stale id whenever the engine's is fresher.
  The guard covers `client_remove` as well as the two disconnect forwards — it is part of the same
  replay, and because it fires after `Disconnect()` has cleared the field, the guard holds a value
  copy rather than a pointer into it. An empty cached id falls through to the engine rather than
  publishing `""`, since `ke::AString::chars()` returns `""` and never NULL.
  ⚠️ **No test coverage** (needs two clients behind one NAT + a ≥10s timeout). Watch
  disconnect-save SteamIDs after the cut that ships it.

- **`client_connect`/`client_authorized` fired twice per player per map change (AX-08).**
  `Steam_NotifyClientConnect_RH` runs first in `SV_ConnectClient` and already does
  `Connect()` + `client_connect` + `Authorize()` + `client_authorized`; `ClientConnected_RH` then
  re-ran `Connect()` unconditionally. The duplicate forwards are the visible symptom — the damaging
  part is that `Connect()` sets `authorized=false` and memsets `flags[]`, so the second call
  discards the admin flags the first authorize just resolved, and `SV_Spawn_f_RH` re-authorizes and
  fires `client_authorized` again. Metamod fires each exactly once, so this is an extension-mode
  parity gap. Now gated on `initialized`, which `Disconnect()` clears at map change so a genuine new
  session still connects. `client_connectex` is deliberately **outside** the gate — it has no
  counterpart in the Steam hook, and Metamod fires it every map change, so gating it alongside
  `client_connect` would have silently stopped delivering it. `name`/`ip` are refreshed on the skip
  path too: the Steam hook caches the name before `SV_ExtractFromUserinfo` runs, and those fields
  feed `admin.sma`'s `FLAG_IP` matching. ⚠️ Untested against a live map change with players.

- **Unguarded DODX message sends could kill the server (AX-20, and four more).**
  `MESSAGE_BEGIN` with type 0 is `Sys_Error` — the engine terminates the process — and every
  `gmsg*` id is 0 until `RegUserMsg` interception captures it. The 2.7.22 sweep guarded three send
  sites; `dodx_set_user_team` was missed (AX-20). A first sweep wrongly reported a second miss in
  `dodx_set_scoreboard_team_name` — that site was **already guarded**; the duplicate has been
  removed. Re-sweeping for both send forms found the ones actually missing: `dod_set_weaponlist`
  (`NBase.cpp`), where `GET_USER_MSG_ID` resolves through Metamod's `gpMetaUtilFuncs` — never
  assigned in extension mode, so a **NULL deref**, not a type-0 `Sys_Error`; plus
  `CObjective::InitObj`, `CObjective::SetObj` and the heal-back `gmsgHealth` send, all on
  objective/health paths and far more reachable than the natives. All nine sends in the module are
  now guarded, verified by enclosing function rather than a fixed line window.
  `set_user_team` returns 1 (the team change already applied; only the client refresh is skipped).

- **Extension mode never loaded `cmdaccess.ini` (AX-09/AX-22).** The extension init
  called `FlagMan.SetFile()` and stopped; `LoadFile()`'s only other caller is
  `C_Spawn`, reached solely through the Metamod function table, so the file was
  named and never parsed and every rule in it was silently discarded. `LoadFile()`
  now runs at two sites mirroring the `g_log.MapChange()` pattern beside it — the
  init path for the first map, `KTPAMX_ReloadPlugins()` for every map change after
  — which reproduces Metamod's per-map reload, so an edit takes effect on the next
  map change as the file's own header promises. Blast radius was measured before
  arming: of the 62 rules on the live fleet, 59 name plugins that are not loaded
  and the 3 that touch loaded plugins already match the flags those plugins
  register, so switching the loader on is a behavioural no-op today.

- **`g_players_num` never decremented on disconnect in extension mode.** Metamod
  decrements in `C_ClientDisconnect`, which the extension path never reaches, while
  the increment (`SV_Spawn_f_RH`) is a ReHLDS hook that does run — so
  `get_playersnum()` (the no-argument form, which returns the cached counter rather
  than iterating) over-counted after every mid-map disconnect until the next map
  change zeroed it. `SV_DropClient_PostHook` now decrements under the same `ingame`
  guard as the Metamod path, placed before `Disconnect()` clears that flag.

- **A dropped changelevel could wedge AMXX for the rest of the map (AX-01
  residual).** `PF_changelevel_I_internal` burns its once-per-spawncount queue guard
  whether or not the map was valid, so an invalid `pfnChangeLevel` followed by a
  valid one in the same spawncount latches `g_bMapChangeInProgress` while the queue
  is dropped. `SV_ActivateServer` never runs, nothing clears the flag, and every
  AMXX path that early-outs on it stays dead: tasks, module frame callbacks,
  events, logevents, `.` commands. `SV_Frame_RH` now releases the flag if it is
  still set after 30s of frames — a real transition barely ticks `SV_Frame` — and
  logs it, since reaching that state means the window fired. Teardown latches the
  same flag deliberately and is excluded via a file-scope marker set before the
  latch.

- **Nested execution cleared two re-entry guards early.** `m_InExec` and
  `m_bInStartFrame` were booleans, so a nested call cleared the guard on the inner
  return while the outer was still on the stack. For `m_InExec` that is a
  use-after-free: `unregisterSPForward` frees a forward when `!m_InExec`, so a
  forward re-entering itself could be freed mid-execution. Both are now depth
  counters; all existing tests are against zero, so consumers are unchanged.

- **`registerMenuCmd` leaked an SP-forward slot per duplicate registration.** Its two
  dedup paths returned without storing the forward the caller had just created for
  it — ownership transfers on every call — so a re-registration leaked one slot,
  once per map until the nightly restart. Both paths now release it.

- **DODX conflated "no `point_index` key" with "`point_index` is -1".** The BSP parser used `-1`
  as its key-absent sentinel while `-1` is also a value maps write, so the two were
  indistinguishable and both were silently dropped. `dod_saints2_b3e` and `dod_saints2_b2` carry
  five control points each with an explicit `-1`, so the parser yielded zero usable entries, the
  BSP reorder short-circuited, and CP ordering fell back to entity-scan order — which does not
  match the game DLL's. Presence is now tracked separately from value. A *total* reorder failure
  also stopped being reported as the neutral "BSP parse returned 0 CPs": when the entity scan found
  control points and none survived, it now warns that CP order is unreliable on that map. Ordering
  policy is deliberately unchanged pending KTPAMXX #5.

- **DODX `dodx_test_dump_round_timers` read past the end of unrelated entities.** The
  entity scan matched classnames by substring (`timer`/`round`/`clock`) and then
  dereferenced the `CDodRoundTimer` offsets — 344/348/352 on Linux, so ~356 bytes
  into `pvPrivateData` — on whatever it matched. The substring stays as a discovery
  filter (the native exists because the classname was unknown), but the offsets are
  now only read on an exact classname match; anything else is logged as `SKIPPED`
  with its classname, which is what the scan wanted anyway.

- **DODX control-point / area string setters aliased a transient buffer.** The six
  CP/area string setters in `NCP.cpp` (`CP_name`, `CP_reset_capsound`,
  `CP_allies_capsound`, `CP_axis_capsound`, `CP_targetname`, `CA_target`) stored
  `MAKE_STRING(szValue)`, which aliases AMXX's shared string buffer instead of
  copying — the next native string fetch overwrites it, corrupting the CP/area
  name. Switched to `ALLOC_STRING` (copies into the engine string pool), matching
  the module's other string-setter sites. Latent today: no plugin calls these
  setters, so the fix is inert until a caller exists. Landed on `master` now so it
  is in place before the CP-init work adds the first consumer. Not cut yet — rides
  the next DODX build; no version bump, no md5 (not shipped).

- **Every client command dispatched through a full linear scan (AX-21/AX-24).** The seven
  `registerPrefix` calls that bucket commands by prefix live only in `C_Spawn`, so in extension
  mode no buckets existed, `registerCmdPrefix` always failed, every registration landed in the
  flat `clcmdlist`, and `clcmdprefixbegin()` always returned null — making the 2.7.2 say/say_team
  separation inert on the fleet. Every say, jointeam, menuselect and class pick from every player
  walked ~200 entries with `stricmp`. Added to extension init, before plugins register anything and
  longest-prefix-first (`findPrefix` matches on the *stored* prefix's length, so a bare `say`
  swallows `say_team`). The reload path needs no counterpart: unlike Metamod, extension mode never
  calls `g_commands.clear()` on map change.
  ⚠️ **This needed a one-word upstream fix to be dispatch-neutral**, flagged per the fork-delta rule.
  `registerCmdPrefix` moves a bucketed command *out* of `clcmdlist` (`CCmd.cpp:196`), and
  `findPrefix` compared with `strncmp` while `matchCommandLine` compares with `stricmp` — so once
  buckets existed, a mixed-case `"SAY .ready"` would miss the bucket, fall back to a `clcmdlist`
  that no longer held the say handlers, and match **nothing**. Extension mode had been accidentally
  immune because it had no buckets. `findPrefix` now uses `strnicmp`, matching the comparison every
  other lookup on this path already used.

- **The vault read empty after the first map change (AX-23).** `KTPAMX_ReloadPlugins` cleared
  `g_vault` but never reloaded it; Metamod pairs its `C_ServerDeactivate_Post` clear with a
  `C_Spawn` `loadVault` every map. So `set_vaultdata` on map 1 persisted to `vault.ini` and
  `get_vaultdata` on map 2 returned `""` with the value still on disk. Latent — no KTP plugin uses
  the vault natives — but it silently broke the documented API for anything that did.

- **`ktp_drop_client` could read an argument that was never pushed (AX-34).** `params[0]` is the
  argument **byte** count, so `params[0] >= 2` is true with a single argument and the optional-reason
  branch read `params[2]` regardless. Now `params[0] / sizeof(cell) >= 2`. Masked today: the shipped
  declaration's `const reason[] = ""` makes the compiler always emit two cells.

- **The double-release tripwire cried wolf on every self-removing task (AX-14).** A `set_task`
  callback that calls `remove_task` on its own id — KTPMatchHandler's countdown tick does exactly
  this — released the forward while `execute()` was still on the stack, so `unregisterSPForward`
  zeroed the refcount and deferred the free via `m_ToDelete`. `executeForwards` then called
  `unregisterSPForward` a **second** time to finish it, and that call hit `m_RefCount == 0 &&
  !m_InExec` and logged "released with refcount already 0 (double release?)". The forward was
  always freed exactly once; only the warning was false — but a tripwire that fires on a routine
  match-path idiom is worse than none, since it buries the real double-release it exists to catch.
  The deferred half now frees the slot directly instead of re-entering the release path. It still
  honours `m_InExec`: with an outer `execute()` of the same forward on the stack, `m_ToDelete` stays
  set and that frame does the free — dropping that check would free a live forward, which is the
  bug the 2.7.25 depth counter was added to prevent.

- **`LogError` lost the error-session header on a dropped write (AX-32).** `KTP_ALogEnqueue` returns
  true on a full ring — deliberately, since falling back to synchronous I/O during a disk stall is
  what the async writer exists to avoid — but `LogError` read that as "written" and latched
  `m_LoggedErrMap`. If the first script error of a map landed while the ring was full, the "Start of
  error session" + map/file header was gone for the rest of the map while every later error line
  logged fine. The enqueue now reports "queued" separately from "handled", and only a real write
  latches. Cosmetic, but it removes exactly the context you want in `error_*.log`.

- **Five ReHLDS hooks lacked the Metamod-mode passthrough (AX-25).** They register from
  `GiveFnptrsToDll`, which Metamod calls *before* `Meta_Attach` — so `g_bRunningWithMetamod` is still
  false and they install anyway. `SV_ClientCommand_RH` and `AlertMessage_RH` would double-dispatch
  every client command, registered `.`-command, logevent and `plugin_log`. `PF_changelevel_I_RH`
  would latch `g_bMapChangeInProgress` with nothing left to clear it (`SV_ActivateServer_RH` passes
  through before reaching the clear), wedging every AMXX path that early-outs on it.
  **`PF_precache_model_I_RH` was the worst of the set** — it fires long after `Meta_Attach` with
  `g_bRehldsExtensionInit` still false, so it would run a *second full AMXX init*: reload plugins,
  re-register every forward and every extension hook. `PF_RegUserMsg_RH` rounds it out (benign —
  duplicates what `C_Spawn`'s `REG_USER_MSG` does). All five now carry the guard the two
  already-correct siblings had. Dormant by configuration; production is extension-only.

- **British/para weapon ids were never remapped in extension mode (AX-16).** `info_doddetect`
  carries `detect_allies_country` / `detect_allies_paras` / `detect_axis_paras`, and Metamod reads
  them through `DispatchKeyValue_Post` — which never fires here. The intended replacement
  (`DODX_DetectMapInfo`) was a stub that was never called and could not have worked anyway: GoldSrc
  does not let you read arbitrary keyvalues back off a spawned entity. So all three stayed 0
  forever, `get_weaponid` never remapped 1→37 (brit_knife), 16→36 (mills_bomb) or 20→33 (folding
  carbine), the TraceLine paths reported grenade id 13 instead of 36, and `dod_get_map_info`
  always answered 0 — silent weapon misattribution into HLStatsX for the whole map.
  Now read straight out of the BSP entity lump, which the CP parser was already doing; the open +
  lump read is factored into `DODX_LoadBSPEntityLump` so both consumers share it. Values are
  assigned on every map (`g_map.Init()` runs once per process in extension mode, so a British
  map would otherwise leave its flag set on the next US map).
  ⚠️ **This changes live behavior — do not read it as dormant.** None of the 12 maps played in the
  last 180 days sets any of the three keys (all 12 confirmed present locally, so that is a real zero
  rather than a missing-file false negative), and none are in the 6-map mapcycle. But **14 installed
  maps do set one**, and six of them — `dod_flash`, `dod_jagd` and `dod_caen` (allies_country),
  `dod_switch`, `dod_zalec`, `dod_sturm` (allies_paras) — are present on **every fleet instance**
  and reachable by `changelevel`. On those maps this cut starts remapping weapon ids into HLStatsX
  and reporting grenade id 36 instead of 13, which `KTPPracticeMode` passes straight to
  `dodx_give_grenade`. `NBase.cpp` handles 36 correctly, so this is right DoD behavior — but it is a
  path that has never executed on the fleet.
  ✅ **Smoke-tested 2026-08-08 on a local HLDS running the md5-pinned binaries**, three maps in one
  process, clean exit 0: `dod_jagd` → `country=1 paras=0 axis_paras=1`, `dod_flash` → `1/0/0`,
  `dod_anzio` → `0/0/0`. The third map is the one that matters — it proves the **per-map reset**
  holds, which is the whole risk given `g_map.Init()` runs once per process. CP parsing came through
  the shared-loader refactor unchanged (3/5/5 control points, all with `point_index`). No cores.
  Remaining untested: the give-grenade leg needs a live client. Its risk is low — the only new value
  reaching `dodx_give_grenade` is 36, which has an explicit case (the trace table's own comment
  reads `{ "grenade", 13, … }, // or 36`), and `dodx_give_grenade` is separately known to fail
  fleet-wide already (~75k `ret=-1`), so this cannot regress a path that currently works.

- **BSP entity-lump tokenizer could walk off the allocation.** With the cursor sitting on the lump's
  terminator, `if (*pos != '"') { pos++; continue; }` stepped past `entData[entLength]` and the
  enclosing `while (*pos && *pos != '}')` then read unmapped heap — a 2 MB lump is served by `mmap`,
  so the next page can be absent and the read is a SIGSEGV at map load. Reachable only from a
  truncated or corrupt BSP that ends inside a `{` block. Guarded at the new `DODX_ReadBSPMapInfo`
  site **and** at the pre-existing twin in `DODX_ReadBSPPointIndices`, which had carried it all
  along. Audited all 97 installed maps with a quote-aware scan (entity values legitimately contain
  `{`/`}`, so a naive brace count reports ~half the pool as malformed — the first pass did exactly
  that): **none can reach it**, so this is hardening against a bad file, not a live crash.

### Removed

- **Dead code, verified unreachable before deletion (AX-11, AX-17, AX-18, AX-19, AX-29).**
  - `C_StartFrame_Post`'s `g_putinserver_mask` block: the mask's only setter lives in
    `SV_Spawn_f_RH`, registered only by extension init, so under Metamod it is never populated and
    under extension mode the `!g_bRehldsExtensionInit` guard is always false. Doubly unreachable.
  - `DODX_OnMessageHandler` (~125 lines): a complete parallel message-dispatch implementation with
    no call site. It encoded guards that diverged from the live `DODX_OnMsgBegin` path, so the real
    cost was a future fix landing in the dead copy.
  - `traceVault.iClassName`: written with `ALLOC_STRING` on every map load, read nowhere. Its
    comments still advertised a "~50µs savings" integer compare that was reverted — following them
    reintroduces the bug that broke `dod_grenade_explosion` and practice-mode grenade refill, so
    both `strcmp` sites now carry that as a tripwire.
  - `CPlayer::CheckShotFired` (~115 lines) plus `oldbuttons`/`lastShotTime`/`nextShotTime`: the only
    call site was commented out, and its embedded weapon fire-rate table was a second encoding of
    `weaponData[]` free to rot. The `dod_client_weapon_fire` forward is unaffected — it fires from
    `saveShot` on the live CurWeapon path, which is exactly why running both double-counted shots.
  - The commented-out `Steam_GSBUpdateUserData_RH` / `ExecuteServerStringCmd_RH` blocks (4 sites).
    The disabling is deliberate and stays; the corpses violated the repo's own no-dead-history rule
    and invited re-litigating hooks already ruled out. One line at the registration site records why.

  **Kept deliberately (AX-28).** `GetRehldsApi`, `GetRehldsFuncs`, `GetRehldsServerData` and
  `Reg`/`UnregModuleFrameFunc` do have zero in-tree consumers — confirmed against a positive control
  (`GetRehldsHookchains`, which dodx does call), after a first probe returned zero for the control
  too and was therefore measuring nothing. They are **not** being removed: they're the entry points
  a future module needs, `REQFUNC_OPT` already tolerates their absence, and withdrawing exported SDK
  surface means a cross-repo churn under the dual-copy rule plus a compat break for anything built
  against it. Marked reserved at the registration site instead. (The review's claim that KTPAmxxCurl
  calls `MF_RegModuleFrameFunc` is wrong — it requests both and calls neither.)

### Changed

- **Log formatting buffers are stack-local, not shared statics (AX-31).** `Log()` and `LogError()`
  formatted into `static` buffers while the enqueue path is explicitly hardened for concurrent
  module-thread producers — the two halves of the async design disagreed about whether
  multi-threaded logging is supported. Two concurrent callers would tear each other's line and hand
  `KTP_ALogEnqueue` a transiently unterminated buffer. No such producer exists today (game thread
  only), so this is latent; ~8KB of stack per call is free on either thread.

- **Writer loop drops the `needFlush` state machine (AX-33).** The log `FILE*` is line-buffered and
  every enqueued text is newline-terminated, so the drain-time `fflush` always ran on an empty
  buffer — ~15 lines that never moved a byte. The one case where it *would* have mattered is
  `setvbuf` failing, whose return was unchecked; that is now checked, with an `_IONBF` fallback,
  which makes the durability guarantee explicit instead of implicit. Shutdown already flushed via
  `fclose`.

- **Corrected the `g_activated` narration and dropped two redundant re-sets (AX-30/AX-38).**
  Extension init set `g_activated = true` unconditionally, then the deferred-precache branch
  claimed "Don't set g_activated yet" and two later sites set it true again. Now set once, where it
  actually happens, with the real reason (it gates teardown/hook paths such as
  `SV_InactivateClients_RH`, not plugin readiness). Separately, `CMisc.h` claimed `IsBot()`/
  `IsAlive()` were out-of-lined "for debug logging" — no such logging exists, and a maintainer
  acting on that comment would re-inline the upstream one-liners and silently drop the
  `pEdict->free` guard, the `authorized` gate before `GETPLAYERAUTHID`, and the NULL-edict check.
  Comments only.

### Documentation

- **`@error` on 21 natives that abort without documenting it.** A native raising `AMX_ERR_NATIVE`
  terminates the calling plugin, which is very different from one that logs and returns 0. Each
  line is written from that native's actual `LogError(...AMX_ERR_NATIVE...)` text rather than a
  guess at what it validates — an `@error` naming the wrong condition is worse than none. Covers
  `amxmodx.inc` (5), `string.inc` (6), `sorting.inc` (3), `textparse_ini/smc.inc` (4),
  `celltrie.inc`, `gameconfig.inc`, `messages.inc`. `clamp`, `hash_string` and `fungetc` are
  deliberately left alone — no condition could be extracted, and approximating one is the failure
  mode above.

- **`dodx_get_round_time` can legitimately exceed `mp_timelimit*60`.** During an
  `mp_clan_restartround` countdown the value is projected from a completion time still in the
  future, so it reports more than the nominal half length. That is correct rather than drift, and a
  consumer that clamps misreports the clock for the whole countdown window.

- **Version stamps.** README header and Version Information said 2.7.22 and the
  Verify-Installation console sample said 2.7.20, against a shipped 2.7.24. Header
  and Version Information now read 2.7.24; the console sample is de-versioned to
  `<version>` so it stops needing a bump every cut (the surrounding format string
  is accurate and unchanged).

- **Three shipped releases were dated "unreleased".** 2.7.22 (2026-07-11),
  2.7.23 (2026-07-16) and 2.7.24 (2026-07-18) now carry their activation dates.
  Added a `## [2.7.21]` stub recording that the core was superseded before it ever
  activated *but its DODX artifact shipped with the 2.7.22 wave* — without a
  header there, a dodx change traced to 2.7.21 had nothing to anchor on.

- **README's DODX native list predated two DODX cuts.** Added
  `dodx_get_round_time` (Score Management), a new Score Persistence line
  (`dodx_set/get_user_deaths`, `dodx_set/get_user_score`,
  `dodx_get_observed_deaths`, `dodx_broadcast_scoreboard`),
  `dodx_set_stats_paused` + `dodx_set_pl_teamname` under HLStatsX Integration,
  and the `dod_client_weapon_fire` per-shot forward next to `dod_damage_pre`
  — with a pointer to the coverage envelope documented in `dodx.inc`, since
  that forward's exclusions (no bots, pause-gated, no dry-fire) are what make
  counts come out wrong.

- **ReHLDS compatibility floor.** The stated `3.22.0.904+` predates the engine
  support 2.7.24 actually needs: extension-mode teardown requires .928+, and the
  `client_infochanged` ordering fix is only reachable on .929+. Noted at the floor
  rather than raising it, since the module still loads below.

- **Build Output table implied five deployed artifacts.** Noted that
  `build_linux.sh` stages only `ktpamx_i386.so` and `dodx_ktp_i386.so`; the other
  three modules build but KTP does not deploy them.

- **`CLAUDE.md`:** dropped a staging note that still described 2.7.19 as
  uncommitted and gated on the ReHLDS .927 canary, and added Chicago to the
  deploy-target table (it was missing entirely — a deploy driven off that table
  would have skipped a whole host).

## [2.7.24] - 2026-07-18

Stack-review cut (`reviews/stack-review-2026-07-15/KTPAMXX.md`): five CONFIRMED P2s, one P3 ride-along, and one ordering fix that `.929` makes reachable. **Core + DODX** delta over 2.7.23 (`ktpamx_i386.so` + `dodx_ktp_i386.so`) — the first cut since 2.7.22 that moves the core, so the console banner (`2.7.24.5551`) matches the shipped artifacts again.

Every item is an instance of one class: **init/teardown that only exists on the Metamod path**. `C_Spawn`, `C_ServerDeactivate_Post` and the DLL-table wrappers never run in extension mode, so the state they own is never reset and the forwards they fire never arrive.

**Deploy notes:** ships alone on its own nightly (never stacked with an engine cut). AX-ORDER must land **before** ReHLDS `.929`, which enables the `SV_ClientUserInfoChanged` call site this fix corrects the ordering for.

### Documentation

#### README gave a wrong path *and* wrong contents for `extensions.ini`

Install step 3 said to create `rehlds/extensions.ini` containing
`ktpamx/dlls/ktpamx_i386.so`. Both halves were wrong. The loader reads
`"%s/addons/extensions.ini"` against `com_gamedir` (`sys_dll.cpp:1067`) with a
CWD-relative fallback (`:1073`) — there is no `rehlds/` path — and each line
resolves as `com_gamedir/<line>` (`:1123`), so the entry needs the `addons/`
prefix. The live fleet file is `dod/addons/extensions.ini` containing
`addons/ktpamx/dlls/ktpamx_i386.so`; verified on an ATL host.

Following the old text failed twice over, and silently both times: the loader
returns without error when no config is found (`:1077`), so the server boots as
vanilla HLDS with no wall-penetration fix, no cvar enforcement and no match
handler. This is the failure mode the `ktp_extension_loaded` sentinel exists to
catch. The same wrong path had propagated to four other docs across the stack
and was corrected in each.

### Fixed

#### AX-01: a failed changelevel wedged all AMXX processing for the rest of the map

`PF_changelevel_I_RH` latched `g_bMapChangeInProgress` unconditionally, but the flag only ever clears in `SV_ActivateServer_RH`. `pfnChangeLevel` merely queues `changelevel <map>` into Cbuf; `Host_Changelevel_f` runs it next frame and rejects an unknown map (`!PF_IsMapValid_I`) *before* `SV_InactivateClients`/`SV_SpawnServer`/`SV_ActivateServer`. The server kept playing, with the flag stuck true — early-outing `SV_Frame_RH` (all `set_task` timers, all module frame callbacks incl. Discord/HTTP), `MessageHook_Handler` (every `register_event`), `AlertMessage_RH` (every logevent) and `SV_ClientCommand_RH` (every `.` chat command) until a later valid map change or a restart. Now latches only when the target map exists, using `IS_MAP_VALID` — literally `PF_IsMapValid_I`, the same predicate `Host_Changelevel_f` rejects on (`sys_dll.cpp:160`), so the guard cannot disagree with the engine and skip a latch on a real map change. A genuine change still latches here, and `SV_InactivateClients_RH` latches again once it is actually under way — as the *first* step inside `Host_Changelevel_f_internal`, before `SV_ServerShutdown`/`SV_SpawnServer`, so even a hypothetical false negative leaves the crash-protection window covered; only the ≤1-frame gap between Cbuf queue and execution goes unlatched, on a live server.

**⚠️ KNOWN RESIDUAL — the wedge is narrowed, not eliminated.** `PF_changelevel_I_internal` consumes its once-per-spawncount queue guard (`last_spawncount`) **regardless of map validity**. So: an invalid game-DLL `pfnChangeLevel` correctly skips the latch here but *still* burns the spawncount; a later valid `pfnChangeLevel` in the same spawncount then latches while the internal silently drops the queue — no changelevel, no `SV_ActivateServer`, flag stuck for the map. Recovery is a console/rcon `changelevel` or the nightly restart. Strictly narrower than the bug fixed (it needs an invalid *then* valid game-DLL changelevel within one map, and DoD gamerules pre-validates with the same `IS_MAP_VALID` before calling `CHANGE_LEVEL`, so the invalid first call is already rare) — but it is the same wedge. **Proper fix is the review's other option: an `SV_Frame_RH` watchdog that clears the flag after N frames with the server still active on the same map. Queued for 2.7.25.** Any watchdog must not fight the deliberate `KTP_ExtensionShutdown` latch (`meta_api.cpp`), which sets the same flag on purpose to suppress plugin code during teardown.

#### AX-02: a mid-map crash-reconnect silently lost authorization and admin flags

ReHLDS's `SV_ConnectClient` reconnect path calls `pfnClientDisconnect` **directly**, and extension mode wraps no DLL table — so `CPlayer::Disconnect()` never ran and `ingame` stayed true from the dead session. `ClientConnected_RH` then re-ran `Connect()` (wiping `flags[]`, clearing `authorized`) while `SV_Spawn_f_RH`'s `initialized && !ingame` gate stayed false: no `client_authorized`, no `client_putinserver`, `is_user_authorized()` permanently 0, and **an admin who crashed lost admin until a full disconnect**. `ClientConnected_RH` now replays the `C_ClientDisconnect` flow (disconnect/disconnected/remove forwards + `Disconnect()` + the `g_players_num` decrement) before `Connect()` when the slot is still `ingame`.

Gated on `ingame` **alone, deliberately not `initialized`** (which the review's fix sketch proposed): `Connect()` sets `initialized = true` (`CMisc.cpp:96`) and `Steam_NotifyClientConnect_RH` re-`Connect()`s every slot on a map-change reconnect, so an `initialized` gate would fire spurious disconnect forwards for every player on every map change — including the `client_disconnected` handlers score-persistence saves from. `ingame` is stale-true only on the crash-reconnect path.

#### AX-03: heap out-of-bounds write on any message with >= 32 parameters

The KTP rewrite of `EventsMngr::NextParam()` pre-allocated a 32-entry parse vault and **removed upstream's growth path**, but every caller writes `m_ParseVault[m_ParsePos]` immediately after `NextParam()` returns. Once `m_ParsePos` reached 32 the guard (`m_ParsePos < m_ParseVaultSize`) went false, nothing grew, and the store went off the end of the heap block. Growth is restored (doubling to fit, copying the old contents) — upstream's initial size was **also** 32, so the pre-allocation optimisation and the growth safety were never in conflict; the fast path still never allocates, and the vault lives for the process, so growth is one-shot rather than per-message churn.

#### AX-04 / AX-05: DODX disconnect cleanup never ran — slot-reuse state inheritance

`DODX_OnSV_DropClient` was fully implemented and documented as live ("replaces FN_ClientDisconnect", and the 2.7.20 entry claims the disconnect-time reset) but **never registered**, so `CPlayer::Disconnect()` never ran in production. A substitute reusing a slot mid-map inherited the leaver's `ingame` flag (so `PutInServer()`/`restartStats()` never ran for them), `weapons[]` stats, `savedScore` (first `ObjScore` computing a negative delta), and `g_observedDeaths` — pushing observed-vs-offset drift past the +1 band KTPMatchHandler 0.10.144 tolerates, silently vetoing the substitute's score saves. LAN substitutes are exactly the trigger. Now registered in `DODX_SetupExtensionHooks`, with the unregister mirrored in `DODX_CleanupExtensionHooks`.

Chain order is load-bearing and left as-is: the handler calls `chain->callNext()` first so the core's `SV_DropClient` hook fires `client_disconnected` while the slot is still `ingame` (plugins save stats there). dodx registers from `OnAmxxAttach` — i.e. during `loadModules()`, before the core registers its own `SV_DropClient` hook — and `addHook` appends equal priorities, so dodx sits outermost and its cleanup runs after the forward. Commented at the registration site.

#### AX-07: previous map's CP index attributed to scores on the next map

`g_lastCapturedCP`/`g_lastCapturedTime` were reset only in the Metamod-only `ServerDeactivate`, so they survived a map change in extension mode. With the new map's clock restarting near 0, `gpGlobals->time - g_lastCapturedTime` went *negative* and stayed under the 2.0s freshness gate for ~30 minutes, letting `dod_score_event` fire with the previous map's CP index (KTPScoreTracker capture logging, match stats). Both globals are now reset in `DODX_OnSV_ActivateServer` beside the `AlliesScore`/`AxisScore` zeroing, along with the custom-weapon `weaponData[].needcheck` flags for parity with the same skipped teardown.

#### AX-15 (P3, ride-along): CP-score correlation window had no negative-delta guard

The pending-CP resolution check `(gpGlobals->time - g_lastCapturedTime) < 2.0f` is trivially true for a negative delta, making the 2-second window effectively infinite after a map change. Now `delta >= 0.0f && delta < 2.0f` at **both** resolution sites (extension and Metamod paths), matching the sibling stale-timestamp guard 2.7.20 already shipped for `g_lastDeathReportTime`. Belt-and-braces with AX-07: AX-07 stops the timestamp going stale, this stops a stale one being trusted.

#### AX-ORDER: `client_infochanged` fired after the name cache was already refreshed

`SV_ClientUserInfoChanged_RH` assigned `pPlayer->name` **before** `executeForwards(FF_ClientInfoChanged)`; the Metamod path (`C_ClientUserInfoChanged_Post`) does the opposite. Plugins detect a rename with the stock idiom — compare cached `get_user_name()` against `get_user_info("name")` — and saw them already equal, so **the rename was undetectable**; `plugins/admin.sma:767-794`'s name-change re-auth is dead in extension mode. The forward now fires before the cache refresh, matching Metamod ordering (`chain->callNext(cl)` still runs first, so the engine has applied the userinfo before we re-read the infobuffer).

Fail-safe and cosmetic today — it can only *suppress* a re-auth, never add one, and fleet admin auth is SteamID-keyed. It ships now purely for ordering: the handler is dead code until `.929` enables the engine call site, and this is the only KTPAMXX nightly before it. Found by the `.929` review, not the stack review.

## [2.7.23] - 2026-07-16

DODX-only delta over 2.7.22 (`dodx_ktp_i386.so` + `dodx.inc`; core unchanged). Groundwork for the closed-loop broadcast half-clock in KTPHudObserver: the overlay clock currently runs on an open-loop `mp_clan_timer` anchor estimate because the engine emits no usable go-live signal (RoundState==1 confirmed never sent at `mp_clan_restartround` completion — prod NY1 4/4 matches + local repro with a real client, 2026-07-11).

### Added

#### dodx: `dodx_get_round_time()` — engine-authoritative half-clock remaining

New native `Float:dodx_get_round_time()` returns the current half's seconds-remaining read straight from CDoDTeamPlay gamerules — the same clock the client HUD renders — replacing KTPHudObserver's open-loop `mp_clan_timer` estimate. Accounting is `mp_timelimit*60 - (gpGlobals->time - m_flDoDMapTime)`, projected from `m_flRestartRoundTime` through the `mp_clan_restartround` countdown so callers get the correct post-go-live value across the whole restart window; `mp_timelimit` is read via a cached cvar pointer resolved in `OnPluginsLoaded` (extension-mode-safe, NULL-checked). Fail-soft `-1.0` on any unavailable/implausible read (no gamerules, unresolved offset, NULL cvar, out-of-range base/remaining); freezes correctly under pause (keys off `gpGlobals->time`). All three gamerules members (`m_flDoDMapTime`, `m_flRestartRoundTime`, `m_bRoundRestarting`) resolve from the shipped `offsets-cdodteamplay.txt` (no new gamedata) and are read only behind the `DODX_HasGameRules()` guard.

#### dodx: round-timer offset resolution + diagnostics (`dodx_test_dump_round_timers()`, `dodx_test_scan_gamerules()`)

Resolves the DoD round-timer field offsets the gamedata has always shipped but nothing consumed — `CDoDTeamPlay::m_flRoundTime`/`m_pParaTimer`, `CDodParaRoundTimer::m_fRoundTimer`/`m_bTimer`, `CDodRoundTimer::m_fRoundTime`/`m_fTimerLength`/`m_bTimer` — at `OnPluginsLoaded` alongside the existing `m_iTeamScores` lookup (all optional, −1 sentinel, fail-soft). Two always-compiled diagnostic natives (house style of the `dodx_test_dispatch_*` set): `dodx_test_dump_round_timers()` logs every candidate field with both derived interpretations (remaining-if-end-time / elapsed-if-start-anchor) plus a timer-suspect entity scan; `dodx_test_scan_gamerules()` is a change-scanner over the documented CDoDTeamPlay extent (576 bytes) that logs each changed dword across the `mp_clan_restartround` completion edge — the tool that located the `m_flDoDMapTime` anchor. Read-only, safe on any map in any state; production plugins must not call them.

## [2.7.22] - 2026-07-11

Supersedes the staged-but-never-activated 2.7.21 (`.new` on the fleet, superseded before its 07-11 nightly). A **core-only** delta over 2.7.21 — the one crash fix below (`ktpamx_i386.so` only). The DODX module and includes are unchanged from 2.7.21 (ship the 2.7.21 `dodx_ktp_i386.so`; no new dodx `.new`). Same platform wave as 2.7.21: core (CForward refcount + CTask re-entry guard + `KTP_ExtensionShutdown`) and DODX/includes (2026-07-06 includes assessment A1/A2/A5/A6 + 07-05 review follow-ups) in one cut.

**Deploy notes:** ship no earlier than ReHLDS .928 activation (the shutdown export is inert until the engine calls it — .928 already live since 07-09); ship the module with or before any plugin written to the new checkable-return contracts (older modules still abort); build the ship artifacts with operator WIP stashed out of the tree (2.7.20 procedure).

### Fixed

#### Core: `hostname` cvar pointer NULL in extension mode — `get_user_name()`/`show_motd()` one deref from a game-thread crash

`cvar_t* hostname` is assigned in exactly one place — `C_Spawn` (the Metamod `pfnSpawn` hook), which never runs as a ReHLDS extension. The extension-mode init path re-does `C_Spawn`'s `mp_timelimit` cache but omitted `hostname`, so it stayed NULL for the whole process lifetime on every ext-mode boot. `get_user_name()` with an out-of-range index (index `< 1` or `> maxClients`, e.g. `get_user_name(0)` for the server name), `show_motd()` with no explicit title, and the per-client `gmsgServerName` write all deref `hostname->string` — NULL+4 → SIGSEGV on the game thread. Version-independent latent bug; surfaced as DAL1's 2026-07-11 mid-match crash (a plugin hit the out-of-range path). Root fix: the ext-init path now caches `hostname = CVAR_GET_POINTER("hostname")` alongside `mp_timelimit`. The three deref sites are also NULL-guarded (degrade to `""`) as defense-in-depth.

#### Core: SP-forward dedup handed out shared handles with no reference counting — live tasks executed the WRONG callback

The 2.6.10 dedup returns the same `CSPForward` handle for identical (amx, function, params) registrations — common under `set_task` (many plugins register the same callback from several sites). `unregisterSPForward` freed the handle when the FIRST holder died, pushing the id onto the free list while other holders lived; the next registration of a *different* function recycled the id, and the surviving holder's timer then executed that other function. Production signature: `task_deferred_discord_fwd` executed 9 times for 8 registrations (the 0.10.137 plugin guard suppressed the extras); the historic 5×-in-1s multi-fire was a *repeating* stale holder; a freed-but-held forward returning 0 silently is the companion lost-timer class (a plausible contributor to the old `.ready` HUD non-persistence reports beyond the 2.7.20 CTask counter fix). `CSPForward` is now reference-counted: `Set()` = 1, each dedup hit increments (and rescues a mid-execute deferred-delete), release decrements, only the last release frees the slot. Non-shared forwards behave byte-identically. An invariant tripwire logs any release observed at refcount 0 on a live, non-executing forward (caller double-release — the class refcounting can't defend against).

#### Core: `CTask::executeIfRequired` re-entry guard

A one-shot task's completion state was only written after its forward returned, so a nested engine frame during the callback could re-enter and double-fire it. Re-entrant calls on the same task object now return immediately; the outer invocation still completes/reschedules it (no starvation).

### Added

#### Core: `KTP_ExtensionShutdown` export — orderly extension-mode shutdown (the CHI1 root fix)

In extension mode nothing ever called the module-detach path at full server shutdown (`Meta_Detach` is Metamod-only; the engine dlclosed extensions cold), so module exit-time destructors ran against an unmapped core — the CHI1:27015 shutdown-segfault class that amxxcurl's atexit guard backstops. ReHLDS .928 dlsym's and calls `KTP_ExtensionShutdown` before its dlclose loop; KTPAMXX now exports it: idempotency latch → extension-init gate (Metamod mode untouched) → teardown-window guard (no Pawn can run) → `PluginsUnloading` forwards → the `Meta_Detach` core-state clear set → `detachModules()` (dodx/reapi/amxxcurl `AMXX_Detach`/`OnAmxxDetach` finally run at shutdown, with core and engine still mapped) → CLog close + async-writer drain (idempotent vs the later `~CLog` at dlclose). Honors the engine contract (post-`Cmd/Cvar/NET_Shutdown`: no cvars, no commands, no engine networking anywhere in the transitive teardown — verified per module). `plugin_end` is deliberately NOT fired here (already fired per map by `SV_InactivateClients`; on direct quit it has never fired in extension mode and running Pawn post-`Cvar_Shutdown` would violate the contract).

#### `dodx`: `weaponData[]` sized to `DODMAX_WEAPONS` — out-of-bounds reads on every DODMAX_WEAPONS-bounded loop (A1+A2)

The table was defined unsized with 42 initializers while its extern declaration (and every loop bound, including hot-path `Client_AmmoX` on every ammo update) used `DODMAX_WEAPONS` = 47. Indices 42-46 read (and, in the deactivate/rank-save clear-loop and `custom_weapon_add`, wrote) past the array into adjacent `.data`. The definition is now `weaponData[DODMAX_WEAPONS]`; the 5 trailing custom-weapon slots zero-initialize (`needcheck=false`) — same state the attach loop was already writing. Pawn side: `dodconst.inc` `DODMAX_WEAPONS` reconciled 46 → 47 to match `xmod_get_maxweapons()` (arrays sized with the old constant and looped to the native overran by one).

#### `dodx`: observed-deaths counter gated per life — structurally exactly-once (defense-in-depth over the 2.7.20 33ms window)

Both death-report paths (Damage hook and `Client_DeathMsg`) shared only the 33ms `g_lastDeathReportTime` window; production still showed `observed = pdata+1` skews when the two reports raced past it. New invariant: a victim dies at most once per life, so `g_observedDeaths[i]` increments at most once between life starts (`g_deathCountedThisLife` flag, re-armed on spawn via PStatus/ResetHUD — both un-gated by stats-pause — plus a PreThink alive-observation backstop, and cleared by the existing lifecycle resets: Init/Connect/Disconnect/`dodx_reset_all_stats`). The 33ms window is retained unchanged as the dedup for `saveKill()` and the `client_death` forward (HLStatsX kill-log semantics untouched).

#### `dodx`: recoverable native failures log + return 0 instead of aborting the calling public (A5 + the filed `dodx_set_team_score` defect)

`MF_LogError(..., AMX_ERR_NATIVE, ...)` raises a runtime error that aborts the caller, so documented "returns 0 on failure" branches were unreachable. Converted to `MF_Log` + `return 0` (10 natives): `dodx_set_team_score` (gamerules missing / invalid team — makes KTPScoreTracker 1.1.2's checked branch live), `dodx_get_team_score` (invalid team), `dodx_broadcast_team_score` (invalid team / message not registered), `dodx_set_scoreboard_team_name` (invalid team / message / empty name), `dodx_broadcast_scoreboard` (ScoreShort not registered), `dodx_set_grenade_ammo` / `dodx_get_grenade_ammo` (invalid grenade type), `dodx_send_ammox` (AmmoX not registered), `dodx_set_user_team` (invalid team), `dodx_flush_all_stats` (forward not registered). Kept as genuine aborts: out-of-range weapon/player ids, `dod_weapon_type`/`get_map_info` bad constants, the `custom_weapon_*` domain checks, and `dodx_give_grenade`/`dodx_strip_grenade` invalid type (contract documents `@error`). dodx.inc return-contract docs updated to match.

### Changed

- `dodx.inc`: `dod_damage_pre` now documents that grenade damage reduction is a post-hoc heal-back gated on the victim being alive — 100% reduction cannot save a raw-lethal hit (the pre-TakeDamage hook is deliberately not built).
- `dodx.inc`: declared the registered-but-undeclared aliases `dod_get_user_team`, `dod_get_wpnname`, `dod_get_wpnlogname`, `dod_is_melee`.
- `reapi.inc` / `reapi_gamedll.inc` / `reapi_gamedll_const.inc` / `reapi_rechecker.inc`: mirrored KTPReAPI `3d88291` contract docs (RegisterHookChain failures now log + return INVALID_HOOKCHAIN, no abort) — copies byte-identical again per the dual-copy rule.
- `reapi_version.inc`: `REAPI_VERSION` 529362 → 529365 (sync with KTPReAPI 5.29.0.365).

## [2.7.21] - superseded by 2.7.22, never activated

Staged fleet-wide as `.new` but superseded before its nightly swap, so no fleet
instance ever ran this core. Its content is described inside the 2.7.22 entry
above (2.7.22 is a core-only delta over it). The **DODX** artifact did ship: the
2.7.22 wave deployed the 2.7.21 `dodx_ktp_i386.so` unchanged, so a dodx change
traced to this cut landed on the fleet even though the core did not.

---

## [2.7.20] - 2026-07-05

Fix wave from the 2026-07-05 full-stack code review (P0 #1/#2/#3, P1 #9, plus Part-1 P2 hygiene). No new natives, no include changes — plugins do not need a recompile.

### Fixed

#### `dodx`: `g_observedDeaths[]` never reset in extension mode — score-persistence validation gate rejected nearly all saves

The only reset lived in `CPlayer::Connect()`, which extension mode deliberately never calls, so the counter was monotonic for the whole server process while scoreboard pdata `m_iDeaths` zeroes every map load. KTPMatchHandler's offset-validation gate (`save_player_score`) compared the two and rejected nearly everything — the feature has been silently no-oping in production even though the `+4` pdata offset is correct (confirmed by the 2026-07-04 fleet log sweep). Four lifecycle sites now keep the counter in step with pdata:

- `dodx_reset_all_stats()` zeroes all slots (match-start baseline);
- `CPlayer::Init()` zeroes per-slot (per-map, matches pdata's map-load zero);
- `CPlayer::Disconnect()` zeroes per-slot so a mid-map substitute joining a recycled slot doesn't inherit the leaver's tally (`Init()` is skipped for slots that already have an edict; safe vs the disconnect-save because the drop-client hook runs the chain — and therefore the plugin's save — before this POST cleanup);
- `dodx_set_user_deaths()` re-baselines the counter to the value it writes, so a restored player's next save doesn't mismatch by exactly their restored deaths (restore→re-disconnect flow).

Companion plugin-side fixes (slot leak, intermission gate, cross-half staleness) land in KTPMatchHandler 0.10.141.

#### `dodx`: death dedup guard made symmetric — DeathMsg-first ordering double-counted deaths

The 33ms `g_lastDeathReportTime` window was only checked in `Client_DeathMsg`; the Damage-hook death branch fired `saveKill()` + the `client_death` forward + the observed-deaths increment unconditionally. When DeathMsg processed first, the same death was reported twice — double kill/death log lines into HLStatsX (silent stats corruption in fleet builds) and a further-inflated observed-deaths counter. The Damage-hook side now checks the same window before reporting. Also fixed on both sides: a negative time delta (server time restarts at map change) is no longer treated as "inside the window" — stale timestamps from the previous map could suppress legitimate death reports early in the next map.

Known limitation (symmetric counterpart of the one already documented in `Client_DeathMsg`): when the guard suppresses the Damage-side fire because DeathMsg won the race, `saveKill()` is skipped — the attacker's DODX weapon-stat kill credit is lost for that death, same as any DeathMsg-only death (world/suicide) today. The forward still fires exactly once.

#### Core: `CTask` active-count double-decrement on task self-removal — all `set_task` timers could silently stall

`removeTasks()` decremented `m_ActiveCount` even when the removed task was the one currently executing; `startFrame()`'s post-execution free check then decremented again for the same task. One `remove_task(own_id)` inside a task callback — a standard AMXX idiom, used by six self-removing tick tasks in KTPMatchHandler alone — skewed the counter toward 0. Once it hit 0 with real tasks pending, `startFrame()`'s fast path stopped iterating and **every timer on the server went dead** until some new `set_task` call bumped the counter. Matches the field-reported ".ready/.confirm HUD not persisting" symptom. `removeTasks()` now skips the decrement for an in-execute task and lets the post-execution check own that transition.

#### Core: `CForward` string-pointer mitigation widened (bounded scan, page-crossing probes, write-back writability)

The 2.7.12 `mincore()` check covered less than its commit message claimed: it probed only the first page (so `strlen` could still walk off a mapped page into an unmapped neighbor and SEGV), and the FP_STRINGEX write-back reused the read check (a readable-but-read-only page — e.g. a string literal passed through a mismatched param type — still SEGV'd on write). Now: the read side does a bounded per-page-probed scan (32KB budget; unterminated-within-budget is treated as garbage, logged, and passed as `""`), the STRINGEX read copy is clamped to the 128-cell allot (an over-long incoming string could overrun the AMX heap block), and the write-back is bounded (replaces `amx_GetStringOld`'s copy-until-zero-cell, which had no output bound) behind a pipe-based writability probe of the exact byte range (`write()`/`read()` round-trip through a pipe EFAULTs instead of faulting; falls back to prior behavior if the pipe can't be created). Documented residual: freed-but-still-mapped heap and PROT_NONE regions still pass the mapped-page check — the mitigation catches wild pointers into unmapped space, which is the class seen in fleet cores.

### Changed

#### Core: async log writer hygiene

- Writer-thread spawn is now double-checked under the queue mutex (the old check-then-act could double-spawn if a module thread ever logged concurrently with the game thread).
- The 4.4MB ring is heap-allocated on first use instead of static BSS (allocation failure falls back to synchronous logging).
- Dequeue copies only the used bytes of each op instead of the full 4.3KB struct while holding the mutex.
- Linux link now passes `-pthread` explicitly (previously resolved only via glibc ≥ 2.34 folding libpthread into libc).

## [2.7.19] - 2026-07-03

### Changed

#### Core: async AMXX log writer — `CLog::Log`/`LogError` no longer touch disk on the game thread

`CLog::Log` (amxx_logging 1/2) and `CLog::LogError` did `fopen("a+")` + `fprintf` + `fclose` per line on the game thread. Each cycle joins an ext4 journal transaction, and on the fleet's consumer SSDs a journal commit in flight blocks that join for up to ~165ms — a whole-server frame freeze. The 2026-07-03 NYC perf/bpftrace investigation proved this was the last remaining 100ms+ spike class (17/17 traced stalls matched AMXX log lines to the second; a live match ate repeated stalls 17:00–18:10 ET), the same disease KTP-ReHLDS 3.22.0.927 cured for engine `Log_Printf`.

The fix mirrors the .927 design: a dedicated writer thread owns the `FILE*`; the game thread only formats the line and enqueues it into a 1024-slot ring (full queue = drop + count, never block). Each op carries its fully resolved target path, so daily rollover (type 1), per-map files (type 2), error logs, and the map-change header/footer lines all flow through one ordered queue — the writer closes/reopens when the path changes. The writer opens files line-buffered (`setvbuf _IOLBF`), so a crash loses at most the in-flight line — the same durability as the old open/write/close cycle. On write error it drops the handle and retries a fresh open on the next line.

- Gate: localinfo `amxx_log_async` — default on; set `localinfo amxx_log_async 0` for the exact legacy synchronous path. Latched per map in `MapChange()`, like the engine's `ktp_log_async` at `Log_Open`.
- `pthread_create`/`CreateThread` with a synchronous fallback if thread creation fails (built with `-fno-exceptions`; `std::thread` can't fail cleanly).
- Shutdown: the `CLog` destructor (which runs inside `dlclose` at `Host_Shutdown` → `ReleaseEntityDlls`) drains the queue and joins the writer, so the final lines — including "Log file closed." — hit disk before the `.so` unmaps. This is the real production path: `Meta_Detach` never fires in extension mode, and `dod_i386.so` owns the `pfnGameShutdown` slot (verified via relocations: `GameShutdown__Fv`), so the loader's only-if-empty merge can't take an extension hook. The writer's mutex/condvar are heap-allocated on first use and deliberately never destroyed, so the destructor path is immune to cross-TU static-destruction order.
- `CreateNewFile` still creates/truncates the file synchronously (one metadata op per map change) — its filename scan probes on-disk existence, so a writer-deferred create would let back-to-back map changes reuse and clobber a name; only the header line is queued. Create failure keeps the legacy behavior (ALERT + `amxx_logging 0`).
- Dropped lines (full queue, or open/write failure on the writer thread) are counted and reported to the server console at the next map change (`[AMXX] async log writer dropped N line(s)…`), mirroring the engine's `logq_drops=`.
- Behavior change (accepted tradeoff): with async on, a log file deleted mid-map is no longer recreated per line — the writer holds its handle until the path changes (next map or day), and a persistently broken log path no longer disables AMXX logging mid-map; it surfaces via the drop counter instead.
- Console echo (`print_srvconsole`) is unchanged and stays synchronous (measured µs).
- amxx_logging 3 (HL logs) is unaffected — it already routes through the engine's async writer.

### Fixed

#### Extension mode never ran `CLog::MapChange()`

The extension port only called `SetLogType()` once at startup — Metamod mode runs `g_log.MapChange()` from `C_Spawn` on every map. Consequences before this fix: per-map log rotation (`amxx_logging 2`) silently never rotated in extension mode, the `-------- Mapchange to <map> --------` marker never appeared in AMXX daily logs, and (new in this release) the `amxx_log_async` latch and drop-counter report would never have run. Extension startup and `KTPAMX_ReloadPlugins()` now call `MapChange()`, matching Metamod behavior exactly. Observable change: AMXX daily logs on the fleet gain the standard per-map `Mapchange` marker lines.

## [2.7.18] - 2026-06-11

### Added

#### `dodx`: `dod_client_weapon_fire(id, weapon, Float:gametime)` per-shot forward

Fires on every primary-attack actuation from `CPlayer::saveShot` — the single shot-accounting chokepoint — so it catches pure-miss shots the `client_damage` hits-stream never reports. Server-side enabler for the fire-cadence clock (wheel-turbo detection) and future per-fire timing detectors.

`saveShot` is shared by the clip-decrement path and the hitscan-trace, grenade, rocket, and melee-gated damage paths, so the forward also fires for grenades/rockets/melee. That is correct for an actuation/input-multiplication clock; a firearm-only consumer must filter by weapon id. `gametime` is `gpGlobals->time` at the fire, passed via `amx_ftoc` like other float cells.

Backward-compatible — plugins that don't register the forward are unaffected. Consumers recompile against the updated `dodx.inc`.

## [2.7.17] - 2026-05-21

### Added

#### `dodx`: Per-player score / deaths native infrastructure for mid-match score persistence (spike branch B+C+broadcast)

Built on the existing 5/11 v1.2 spike (commit `851295e4` — added `dodx_get/set_user_deaths` + `dodx_get/set_user_score` natives writing to `STEAM_PDOFFSET_DEATHS` / `STEAM_PDOFFSET_SCORE` in pvPrivateData). Three composed changes round out the design after 5/21 client-test discoveries:

**1. Independent `g_iScoreDeathsOffsetAdjust` global** (`dodx.h` + `moduleconfig.cpp`). Splits the score/deaths offset adjust from the grenade adjust (`g_iLinuxPdataOffsetAdjust`). Both default to `+4` (Ubuntu 24.04 baremetal fleet), but grenade is auto-detect-promoted to `+5` at first grenade op via the heuristic in `moduleconfig.cpp:1987` — which 5/21 evidence proved is correct for grenades but FALSE-POSITIVE-promotes score/deaths offsets one int past the correct location. Two field families, two different correct adjusts on the same OS build. Score/deaths keep their own adjust and intentionally skip the auto-detect (the heuristic doesn't generalize — non-zero-int-at-offset ≠ correct-field). Override via new `dodx.ini` key `score_deaths_offset = N`. Confirmed offsets via disassembling production `dod_i386.so` md5 `4f4727b2…`: `m_iObjScore` at byte `0x780` (int 480 = base 476 + 4), `m_iDeaths` at byte `0x784` (int 481 = base 477 + 4) — see `KTPMatchHandler/research/OFFSETS_RESEARCH_2026-05-21.md`.

**2. `dodx_get_observed_deaths(id)` native + dedicated `g_observedDeaths[33]` counter** (`NBase.cpp` + `usermsg.cpp` + `CMisc.cpp` + `dodx.inc`). Engine-authoritative ground-truth death counter for the validation gate. Ticks once per death event in `usermsg.cpp`'s death paths — both the Damage hook (deaths via normal frag flow) and `Client_DeathMsg` (suicides via `kill` console + world deaths). The pre-existing 33ms dedup gate against `g_lastDeathReportTime[]` already prevents double-fire, so the new counter stays one-tick-per-death. Reset on `CPlayer::Connect` so reconnects don't inherit the prior session's tally.

Selected over the obvious alternatives:
- `pPlayer->life.deaths` (DODX `CPlayer` stat) — 5/21 verified under-counts: only ticks via `CPlayer::saveKill` from the Damage hook path, so `kill`-console suicides bypass it. Returned 0 against scoreboard=2 in the 5/21 test.
- AMXX core `get_user_deaths(id)` — its `Client_ScoreInfo` hook on the `ScoreInfo` user message doesn't catch DoD's death broadcasts. DoD doesn't even register `gmsgTeamInfo` server-side; its scoreboard updates flow via `gmsgScoreShort` / `gmsgScoreInfoLong` instead, neither handled by AMXX core. Returned 0 with scoreboard=2 in the same 5/21 test.

**3. `dodx_broadcast_scoreboard(id)` native** (`NBase.cpp` + `dodx.inc`). Refreshes a player's scoreboard row immediately by sending a `ScoreShort` message in DoD's exact native format (BYTE id + SHORT m_iObjScore + SHORT frags + SHORT m_iDeaths + BYTE 1). Format derived from disassembling the broadcast site immediately after `inc DWORD PTR [eax+0x784]` in `CDoDTeamPlay::PlayerKilled` (b2774-b27ee in `dod_i386.so`). Uses direct engine-func `MESSAGE_BEGIN`/`WRITE_BYTE`/`WRITE_SHORT`/`MESSAGE_END` — the same pattern as `dodx_broadcast_team_score` (proven safe since v0.10.20 per the historical CLAUDE.md note), explicitly NOT the AMX `message_begin` Pawn native path which crashed ATL:27019 on 5/21 v1.3.1 RESTORE (vtable lookup segfault at `ktpamx_i386.so+0x561c3`).

**Tested 2026-05-21 on ATL:27019 baremetal:** full SAVE → disconnect → reconnect → RESTORE cycle validated end-to-end. Scoreboard refreshed immediately on RESTORE with no crash. Validation gate caught the offset-vs-observed mismatch in earlier iteration (when `life.deaths` was the ground truth) — proving the gate works as designed.

**Branch state:** This commit lands on `feature/dodx-score-persistence-spike-v1.2`; do NOT merge to master until consumer plugin (`KTPMatchHandler`) is also ready + fleet-deploy pipeline (`.new` push to all 25 instances) is wired. The plugin side is on `main` of `KTPMatchHandler` waiting on the same upstream gate.

---

## [2.7.16] - 2026-05-06

### Fixed

#### `client_infochanged` forward + `CPlayer::name` cache stuck at connect-time name in extension mode
`get_user_name()` reads `CPlayer::name`, an internal AMXX cache. That cache is only refreshed by `C_ClientUserInfoChanged_Post` (`amxmodx/meta_api.cpp:1635`), which is wired into `gFunctionTable_Post.pfnClientUserInfoChanged` — the Metamod DLL-export table. In extension mode there is no Metamod, so the engine calls the game DLL's `pfnClientUserInfoChanged` directly and the AMXX post-hook never fires. Two consequences:

1. The `client_infochanged` forward never fires, contradicting the audit note in `KTPAMXX_NATIVE_AUDIT.md` ("Not needed").
2. `CPlayer::name` stays frozen at the connect-time name. Every subsequent `get_user_name()` call — including the one a plugin makes inside its own `dod_client_spawn` / `client_putinserver` handler on respawn — returns the stale name even after the player ran `setinfo "name" "..."` mid-life. The engine's `pEdict->v.netname` is updated correctly (the in-game DeathMsg kill feed reads the new name), creating a visible divergence between AMXX-driven HUDs and the engine's own scoreboard.

Discovered 2026-05-03 against the production fleet: a player connected as `金緑ぎ子供[bc]`, renamed to `incite` mid-match via setinfo, died and respawned multiple times, and AMXX-fed HUDs (DoD HUD Observer overlay) still rendered the original CJK name while the in-game kill feed showed `incite`.

**Fix:** Added extension-mode `SV_ClientUserInfoChanged_RH` hook in `amxmodx/meta_api.cpp` (forward decl beside the other extension-mode hooks; definition next to the disabled `Steam_GSBUpdateUserData_RH` placeholder block, which had been left as a dead pass-through under the wrong assumption that `C_ClientUserInfoChanged_Post` covered the extension-mode path). Registered via `RehldsHookchains->SV_ClientUserInfoChanged()->registerHook(...)` in the extension-mode init block alongside `Steam_NotifyClientConnect`. The handler calls `chain->callNext(cl)` first (post-hook semantics so the engine's userinfo update has applied), then short-circuits in Metamod mode to avoid double-firing, validates the client/edict/index/initialized/ingame, skips fakeclients, re-reads the infobuffer via `GET_INFOKEYBUFFER` + `INFOKEY_VALUE`, and only refreshes `pPlayer->name` + fires `FF_ClientInfoChanged` when both the infobuffer and name key are present (defensive against engine infobuffer corruption / connect-time races, which would otherwise reproduce the same stale-cache bug class). Flipped the `client_infochanged` row in `KTPAMXX_NATIVE_AUDIT.md` from N/A / "Not needed" → OK / `SV_ClientUserInfoChanged` / "Userinfo changes; refreshes `CPlayer::name` (`get_user_name`)".

**Compatibility:** Strictly additive. In Metamod mode the new hook is a no-op pass-through (early `return` after `chain->callNext(cl)` when `g_bRunningWithMetamod` is true), so the existing Metamod path through `C_ClientUserInfoChanged_Post` is untouched. The `client_infochanged` forward signature is unchanged. No plugin source needs recompilation. The ReHLDS hookchain `SV_ClientUserInfoChanged` was already exposed in the API (`public/resdk/engine/rehlds_api.h:383`) — this PR simply consumes it.

**Verification:** `bash build_linux.sh` build succeeds. Pre-push hook compile of the consuming plugin (DoD HUD Observer's `KTPHudObserver.sma`, which calls `get_user_name()` from `dod_client_spawn` / `client_authorized` / roster dump paths) passes. End-to-end behavior reproducible by connecting under one name, calling `setinfo "name" "newname"` mid-life, and observing that the next AMXX-driven HUD update reflects the new name without requiring a respawn cycle.

---

## [2.7.15] - 2026-04-30

### Fixed

#### `ktp_version_reporter.inc` — silent truncation past 2 entries (engine `MAX_KV_LEN=127` cap)
The shared `amx_ktp_versions` rcon command was reporting only the first 2 plugins by load order (KTP Admin Audit, KTP Cvar Checker) instead of all 9 KTP plugins that adopted the include 2026-04-25. Discovered 2026-04-30 09:43 ET against ATL:27015 — a `localinfo` console dump showed `_ktp_v_data` capped at 113 bytes containing exactly two entries.

Root cause was structural to the v1 include design: it accumulated all entries into a single `_ktp_v_data` localinfo string. GoldSrc/ReHLDS `Info_SetValueForStarKey` (which `set_localinfo` resolves to) enforces a per-value cap of `MAX_KV_LEN = 127` chars (see `KTPReHLDS/rehlds/engine/info.h:34` + `info.cpp:611`). The first 2 entries (113 chars) fit; the third would push past 127 → silently rejected at the engine boundary, while AMXX's `set_localinfo` Pawn native returns 1 (success) regardless.

##### Changed
- **`plugins/include/ktp_version_reporter.inc`** — Replaced the localinfo-string accumulator with an AMXX multi-forward (`CreateMultiForward("KTP_OnVersionDump", ET_IGNORE, FP_CELL, FP_ARRAY)`). Each plugin owns its own one-line dump via a `public KTP_OnVersionDump(id, counter[1])` callback; the rcon handler fires `ExecuteForward` and lets every plugin print its own line. The counter uses `PrepareArray` with copyback so each plugin can increment `counter[0]` for the totals footer. Localinfo is now used only for a single-byte `_ktp_v_reg` flag (well under the 127-cap) to gate "first registrant" concmd registration.

##### Compatibility
Plugin source files unchanged — only the include semantics changed. All 9 KTP plugins recompiled cleanly against the new include with no source modifications. Old `_ktp_v_data` localinfo key is no longer written; stale data from prior server runs persists harmlessly until restart.

##### Verification
Activation gated on next 03:00 ET nightly auto-swap (`.new` files staged to all 24 active fleet instances 2026-04-30 ~10:25 ET, md5s verified post-deploy). Post-restart expectation: `amx_ktp_versions` rcon shows all 9 plugins with `Total: 9 KTP plugin(s) loaded`. v1 failure mode captured for forensic record in TODO.md and `info_string_max_kv_len_cap.md` memory.

---

## [2.7.14] - 2026-04-29

### Build system

#### Vendored Metamod headers — drop external `metamod-am` build dependency
KTPAMXX previously required a sibling checkout of `alliedmodders/metamod-hl1` (locally named `metamod-am`) at build time, supplied via the `--metamod` configure flag or the `METAMOD` environment variable. This was confusing — KTP runs in extension mode and never loads Metamod at runtime — and added an external dep that CI workflows had to checkout for every build.

Vendored the actual subset KTPAMXX uses (transitive closure of `<meta_api.h>` and `<sdk_util.h>`: 13 headers, ~126 KB) into `third_party/metamod/`. See `third_party/metamod/README.md` for the file list and update procedure.

##### Changed
- **`AMBuildScript`** — Removed `detectMetamod()` method, the `self.metamod_path` field, and the call to `detectMetamod()` in module init. The conditional `if self.metamod_path: compiler.cxxincludes.append(...)` was replaced with an unconditional `compiler.cxxincludes.append(third_party/metamod)`.
- **`configure.py`** — Removed the `--metamod` CLI option. Build no longer accepts or requires it.
- **`third_party/metamod/`** — New directory containing 13 headers (dllapi.h, engine_api.h, enginecallbacks.h, log_meta.h, meta_api.h, meta_eiface.h, mhook.h, mreg.h, mutil.h, osdep.h, plinfo.h, sdk_util.h, types_meta.h) verbatim from `alliedmodders/metamod-hl1`, plus the upstream GPL `LICENSE.txt` and a `README.md` documenting why and the update procedure.

##### Compatibility
Strictly internal — no runtime behavior change, no plugin-facing API change. The `--metamod` flag and `METAMOD` env var are now silently ignored if passed (option no longer registered). Anything that scripts the build with those vars set will need them removed from the invocation; KTPInfrastructure's `build/amxx/Dockerfile` updated in lockstep (companion KTPInfrastructure 1.5.5).

##### Why now
Identified as cleanup in TODO.md ("Vendor metamod-am headers — drop external build dep"). Cost ~3-4h as estimated. Upstream `metamod-hl1` is essentially abandoned (last meaningful commit ~2018), so vendoring is safe and won't drift.

##### Verification
- `bash build_linux.sh` build succeeds with no compile errors related to the move.
- `obj-linux/packages/base/addons/ktpamx/dlls/ktpamx_i386.so` produced at expected ~6.9 MB.
- Pre-existing warnings (sh_tinyhash.h `Walloc-size-larger-than`, ld text relocation in natives-asm.obj) unchanged — unrelated to this change.

---

## [2.7.13] - 2026-04-23

### Fixed

#### DODX forwards silently stall across map changes — `g_pFirstEdict` per-map re-init blocked by `FNullEnt` check + no recovery path in PreThink
Two chained bugs in `modules/dod/dodx/moduleconfig.cpp` caused every DODX-forward-based event (`kill`, `damage`, `prone_change`, `player_spawn`, `player_team_change`, `flag_captured`, `player_score`) to go silent within hours of server restart on all three production KTP hosts (DEN5, ATL1, NY1), with AMXX core hooks & polling tasks still firing. A full `restart` was the only known workaround.

**Bug #1 — `DODX_OnSV_ActivateServer` used `!FNullEnt(pWorld)`** (line 1160). `FNullEnt(edict 0)` returns TRUE because edict 0 IS the world entity — the same issue that was fixed in `DODX_SetupExtensionHooks` in 2.7.5 (`b95b82c1`) via the comment *"Do NOT use FNullEnt — edict 0 IS the world entity (index 0 is valid)"*. That fix was applied to the attach-time fallback path but missed the per-map hook path, so every map change's init was silently skipped. Replaced the check with a plain `if (pWorld)` and added an `MF_Log` on the `pWorld == NULL` branch so future hook-miss conditions surface in logs instead of stalling silently.

**Bug #2 — `DODX_OnPlayerPreThink` had no recovery path after 2.7.4 removal** (lines 947-948). Commit `096adb70` replaced the `ENTINDEX()`-based fallback with a hard `return`. Once the per-map init failed (for any reason, not just bug #1), forwards stayed silent until plugin re-attach. Restored the fallback with an explicit `tmpIndex >= 1 && tmpIndex <= maxClients` bounds check (addresses the original "unsafe fallback init" concern), extension-mode-only (Metamod builds untouched), and logs via `MF_Log` so recoveries are visible.

**Evidence:** Symptom isolation is mathematical — every silent event type routes through the `g_pFirstEdict` gate; every event type that keeps firing (team_score, time_sync, flags_init, player_connect, user_say) does not. Live `restart` verification on ATL1 confirmed attach-time fallback is what re-enables forwards. Local 4h/589-rotation stress test on vanilla HLDS did not reproduce, ruling out rotation count & wall-clock uptime as standalone triggers — prod-specific (KTP-ReHLDS hook behavior + real HLTV/player churn) is what eventually makes `DODX_OnSV_ActivateServer` skip init on a given map.

**Risk:** Patch #1 is a strict re-application of 2.7.5's sibling-path fix — same reasoning, same happy-path behavior. Patch #2 restores pre-2.7.4 behavior with added bounds check, extension-mode-guarded. Happy-path Metamod builds and correctly-initialized extension-mode servers are untouched.

**Credit:** Diagnosis and patch by @JimmyLockhart65616 (PR [#4](https://github.com/afraznein/KTPAMXX/pull/4)).

---

## [2.7.12] - 2026-04-22

### Fixed

#### Forward execution UAF crash — `CForward::execute` / `CSPForward::execute`
Both forward-execution paths (global forwards in `CForward.cpp:67` and single-plugin forwards at `CForward.cpp:289`) had a defensive check that rejected only `NULL` and pointers `< 0x1000` before calling `strlen()` on `FP_STRING` / `FP_STRINGEX` parameters. In practice, use-after-free on scheduled tasks (e.g. `set_task` with a string param whose backing memory was freed between registration and fire) leaves a high-value garbage integer in the cell slot — a value like `0x3f145406` passes the `< 0x1000` check but points to an unmapped page, and `strlen()`'s SSE-accelerated `movdqu` instruction SEGVs the entire server process.

Replaced the existing check with a new helper `amxx_is_string_ptr_readable(ptr)` that combines the old NULL/low-page rejection with a `mincore()` syscall to verify the containing page is actually mapped. Unmapped pages are rejected and the string defaults to `""` with a diagnostic warning logged instead of crashing. Windows builds fall through to the old behavior (no `mincore()` equivalent and this crash pattern is i386-Linux-specific on our deployment).

Also applied the same check to the `FP_STRINGEX` writeback path (`CForward.cpp:196` and `:414`) which had the identical vulnerability on copy-back — a stale pointer would SEGV inside `amx_GetStringOld`'s `memcpy` after the plugin's param was modified. Both read and write paths now use the helper consistently.

Fleet impact: 15 segfaults captured across Atlanta (2026-04-21) and New York (2026-04-22) — all traced to this path via gdb on `/tmp/core.hlds_linux.*` dumps captured after the core-dump fleet rollout earlier the same day.

---

## [2.7.11] - 2026-04-19

### Added

#### Live CAreaCapture state natives (PR #1 by JimmyLockhart65616)
Resized `pd_dca.unknown_block_16` so `cap_mode` lines up with `m_iCapMode` per `offsets-careacapture.txt` gamedata (Win=492, Linux=512). Renamed `iunk_*` slots to match in-game struct fields: `cap_mode`, `is_capturing`, `capturing_team`, `owning_team`, `cap_time` (was `time_to_cap`), `time_remaining` (was `iunk_128`, now float), `num_allies`, `num_axis`. Exposed via `dodx_area_get_data` with new `CA_*` enum values: `CA_num_allies`, `CA_num_axis`, `CA_is_capturing`, `CA_capturing_team`, `CA_owning_team`, `CA_cap_mode`, `CA_time_remaining`. Plugins (HUD Observer, MatchHandler, HLTV) can now read live cap state directly from the engine instead of reimplementing AABB/radius math.

#### DeathMsg handler — suicide / world-kill path (PR #1)
New `Client_DeathMsg` catches deaths the Damage hook misses — suicides via `kill` console and world deaths (fall, drown, trigger_hurt) where no Damage message is sent. Resolves weapon name → wpnindex and dedups against `g_lastDeathReportTime` so the normal kill flow doesn't double-fire.

#### `scripts/pre-push.sh` and `scripts/install-hooks.sh` (PR #1)
Pre-push hook runs `make build-amxx` + `make build-plugins` from a sibling `KTPInfrastructure/` checkout to catch API-breaking changes against every downstream plugin before the push is accepted. Bypass with `git push --no-verify` or `KTP_SKIP_PREPUSH=1`.

### Fixed

#### InitObj → DLL ordering reorder in extension mode (PR #1)
Entity-scan order during `SV_ActivateServer` isn't guaranteed to match the DLL's `SetObj` id space. The first matching InitObj (`newCount == mObjects.count` and `!g_cpOrderingFinalized`) now snapshots entity-scan entries, clears `mObjects`, parses the InitObj, and re-pairs each CP's `pAreaEdict` by matching edict pointers. Re-fires `iFInitCP` so SMA plugins rebuild their name cache in DLL order. Stale / partial InitObj messages are skipped.

#### pdata origin unreliable — BSP sort used wrong coords (PR #1)
`DODX_InitCPFromEntities` now reads origin from `pEdict->v.origin` instead of `cpd.origin_x/y`. The pdata origin offsets were unreliable (observed as `(0, world_x)` on dod_anzio), which silently broke BSP `point_index` reorder and mapped CP names to the wrong entity.

#### DeathMsg dedup window too wide (PR #2)
`Client_DeathMsg` used a 100ms dedup window (~12 frames at 120Hz) — much wider than needed since the Damage hook and DeathMsg fire in the same `SV_RunCmd` pass (<1ms apart). Tightened to 33ms (~4 frames), well beyond expected engine jitter. Documented residual edge case (FPS dip >33ms could cause TK misreport) in-code for future debugging.

### Changed

#### CP-init diagnostic logs gated behind `DODX_DEBUG_CP_INIT` (PR #2)
BSP sort entity+bsp dump in `DODX_InitCPFromEntities` and the case 0 / per-CP reorder-list logs in `Client_InitObj` fired on every map change across every instance (~12 lines per map load, 60 per server rotation, 300 fleet-wide). Gated behind compile-time `#ifdef DODX_DEBUG_CP_INIT`. Default off in prod; enable with `-DDODX_DEBUG_CP_INIT=1` when investigating. Summary line (`InitObj: reordered N CPs to DLL order`) and error-condition logs remain. `CVAR_REGISTER` crashes in extension mode, so a runtime cvar wasn't viable.

---

## [2.7.10] - 2026-04-16

### Fixed

#### TraceLine iClassName Comparison Broken
Reverted `iClassName` integer comparison back to `strcmp` in both Metamod and extension mode TraceLine hooks. `ALLOC_STRING` does NOT intern/deduplicate strings in GoldSrc — two calls with the same text (e.g. `ALLOC_STRING("grenade")` in DODX vs the game DLL's own allocation) produce different `string_t` offsets, so the integer comparison never matched. This broke the `dod_grenade_explosion` forward, which meant practice mode grenade refill on explosion stopped working.

#### v2.7.8/v2.7.9 Code Changes Restored
All code optimizations from v2.7.8 and v2.7.9 were lost during the AmxxCurl CMake migration rollback (2026-04-14). Restored: g_putinserver bitmask, module frame callback cache, event vault pre-allocation, WeaponsCheck XOR, grenade object pool.

---

## [2.7.9] - 2026-04-14

### Changed

#### Event Vault Pre-allocation
`EventsMngr::NextParam()` no longer dynamically grows the parse vault with `new`/`delete`/`memcpy` on every resize. The vault is now pre-allocated to 32 entries on first use (game messages have at most ~16 parameters). Eliminates allocation churn during high-frequency message parsing at 1000Hz.

#### WeaponsCheck XOR Bitwise Loop
`CPlayer::WeaponsCheck()` no longer iterates through all 42 weapon slots per player per frame. Uses XOR to find only changed bits, then `__builtin_ctz` to iterate only those weapons. Reduces from 42 iterations to ~2-3 on average (typical weapon pickup/drop). Grenade slots masked out with a static bitmask instead of per-iteration if-chain.

#### Grenade Object Pool
`Grenades` class replaced linked list (`new Obj` per throw, `delete` on expiry, O(n) pointer-chasing scan) with a fixed-size 32-entry pool. Zero allocation at runtime, cache-friendly linear scan, automatic expiry marking on find(). Pool size of 32 far exceeds any realistic concurrent grenade count.

---

## [2.7.8] - 2026-04-14

### Changed

#### g_putinserver Bitmask
Replaced `ke::Vector<int> g_putinserver` with a `uint32_t` bitmask for pending `client_putinserver` forwards. The vector was scanned and compacted every frame during player joins. The bitmask has zero cost when empty (single integer compare), and O(maxClients) bit scan when players are joining — no memory allocation, no compaction, no resize.

#### Module Frame Callback Length Cache
`Module_ExecuteFrameCallbacks()` now caches `g_moduleFrameCallbacks.length()` before the loop instead of calling it per iteration.

#### DODX TraceLine String Lookup
Grenade/rocket classname matching in TraceLine hooks now uses pre-cached `ALLOC_STRING` integer comparison instead of `strcmp()` against 6 traceData entries. The `iClassName` field is initialized during `ServerActivate`/`SV_ActivateServer` when precache strings are available. Saves ~50µs per grenade/rocket hit.

---

## [2.7.7] - 2026-04-14

### Changed

#### Compiler Optimizations
- `-O3` replaces `-O2` for aggressive inlining and loop unrolling
- `-march=native -mtune=native` enables SSE4.2, AVX, BMI instructions on server hardware
- `-flto` (link-time optimization) enables cross-translation-unit inlining for hot paths (AMX execution, native dispatch, DODX stats processing)
- `-fno-math-errno` eliminates redundant errno stores after math calls

---

## [2.7.6] - 2026-04-13

### Fixed

#### ktp_discord.inc: 164ms TLS Handshake Spike on First Discord Request
Every Discord request created a new curl handle (`curl_easy_init`), establishing a fresh DNS + TCP + TLS connection each time. On cold connections to the Cloud Run relay, this blocked the main thread for 100-164ms. Added `CURLOPT_CONNECTTIMEOUT` (2s), `CURLOPT_TCP_KEEPALIVE`, and `CURLOPT_DNS_CACHE_TIMEOUT` (5min) to all curl requests. Added `ktp_discord_prewarm()` that fires a lightweight `/health` GET at config load to establish the TLS connection before any admin action needs it.

---

## [2.7.5] - 2026-04-04

### Fixed

#### DODX Extension Mode: CPlayer Uninitialized on First Map (moduleconfig.cpp)
In extension mode, `g_pFirstEdict` and `g_bServerActive` were set by the `SV_ActivateServer` hook. However, this hook was registered during `DODX_SetupExtensionHooks()` (called from `OnAmxxAttach`), which runs AFTER the server has already activated for the first map. The hook only fired on subsequent map changes. On the first map, `g_pFirstEdict` stayed NULL, causing `DODX_OnPlayerPreThink` to bail out before initializing any `CPlayer` structs. All DODX natives (`dodx_set_user_noclip`, `dodx_give_grenade`, `dodx_set_grenade_ammo`, etc.) silently returned 0 because `CHECK_PLAYER` saw `ingame=false`. Added fallback initialization in `DODX_SetupExtensionHooks` that reads `INDEXENT(0)` directly. Also fixed `FNullEnt` check on world edict (index 0 is valid, not null).

#### DODX Extension Mode: Player Init Blocked by Stats Pause (moduleconfig.cpp)
`DODX_OnPlayerPreThink` checked `isModuleActive()` before initializing players. When stats collection was paused (`g_bStatsPaused` or `dodstats_pause` cvar), new players were never marked `ingame`, permanently breaking all DODX natives for them. Moved player initialization before the `isModuleActive()` gate — player tracking must work regardless of stats pause state.

### Added

#### DODX Natives: `dodx_get_user_movetype`, `dodx_debug_player_state` (NBase.cpp, dodx.inc)
New diagnostic natives for extension mode where the engine module is unavailable:
- `dodx_get_user_movetype(id)` — returns player movetype (3=WALK, 8=NOCLIP)
- `dodx_debug_player_state(id)` — returns CPlayer state bitmask (ingame/edict/free/nullent)

---

## [2.7.4] - 2026-03-24

### Fixed

#### Message Hook RemoveHook Wrong Index (messages.h)
`RegisteredMessage::RemoveHook` called `m_Forwards.remove(forward)` where `forward` is the SP forward ID value. `ke::Vector::remove(size_t)` treats the argument as a position index, so this removed at position `forward` (a random index) instead of position `i` (the matched entry). Stale forward IDs accumulated in the hook vector on every map change cycle of `register_message`/`unregister_message`. Fixed to use `m_Forwards.remove(i)`.

#### Client_ObjScore Stale Player Pointer (DODX usermsg.cpp)
`Client_ObjScore` used a `static CPlayer*` across message parse states without revalidation at case 1. If the edict was freed between case 0 and case 1 (possible during extension mode message dispatch), `pPlayer->savedScore` would read corrupt memory. Added validity recheck (`ingame`, `pEdict`, `pEdict->free`) at the top of case 1.

#### PreThink Fallback Init Removed (DODX moduleconfig.cpp)
`DODX_OnPlayerPreThink` had a fallback `g_pFirstEdict` initialization using `ENTINDEX()` that could run if `DODX_OnSV_ActivateServer` failed. `ENTINDEX` is an engine call that may not be safe during early-stage init. Replaced with a hard guard (`if (!g_pFirstEdict) return;`) since `DODX_OnSV_ActivateServer` is the proper init path.

#### CPlayer::Disconnect Missing Edict Free Check (DODX CMisc.cpp)
`Disconnect()` called `ignoreBots(pEdict)` without first checking if the edict was freed. During crash/map-change sequences, `pEdict->free` can be set before `ClientDisconnect` fires, causing `ignoreBots` to dereference freed entity flags. Added `if (!pEdict || pEdict->free) return;` guard.

#### Event/LogEvent Dedup O(n) Reverse-Lookup Eliminated (CEvent.cpp, CLogEvent.cpp)
Event and log event dedup scanned the full `EventHandles`/`LogEventHandles` table to recover the handle ID for a duplicate registration. Added `m_HandleId` field to `ClEvent` and `CLogEvent`, cached at creation time, enabling O(1) handle lookup during dedup.

#### Rank Save Skipped in Extension Mode (DODX moduleconfig.cpp)
`ServerDeactivate` called `g_rank.saveRank()` unconditionally, performing unnecessary file I/O in extension mode where the rank system is unused. Added `if (!g_bExtensionMode)` guard.

#### CTaskMngr::startFrame Use-After-Realloc (CTask.cpp)
`startFrame()` cached `auto &task = m_Tasks[i]` as a reference, then called `task->executeIfRequired()`. If the callback called `set_task()` → `registerTask()` → `m_Tasks.append()`, the vector's internal buffer could reallocate, invalidating the cached reference. Subsequent `task->isFree()` read freed memory. Fixed by re-indexing `m_Tasks[i]` after each callback instead of caching a reference.

### Added

#### `dodx_set_stats_paused` Native (DODX NRank.cpp, Utils.cpp)
New native `dodx_set_stats_paused(bool paused)` allows plugins to pause/unpause DODX stats collection. When paused, `isModuleActive()` returns false — kills, damage, shots, and ObjScore are not tracked. Used by KTPMatchHandler for round-freeze filtering (pause stats during freeze time, unpause on round live).

---

## [2.7.2] - 2026-03-13

### Fixed

#### CLogEvent Second Overload Last-Char Trim (CLogEvent.cpp)
The variadic `setLogString` overload still had the old `logString[--len] = 0` trim that was correctly removed from the first (va_list) overload. Every log event written through `AlertMessage_RH` in extension mode had its last character silently dropped (typically the closing `"` on DoD log events), which could break `register_logevent` filter matching.

#### MessageHook_Handler Null Chain Propagation (meta_api.cpp)
When `msg` was null, the handler called `chain->callNext(null)` which would propagate null into downstream hooks that dereference `msg`. Changed to return immediately without calling the chain.

#### Say/Say_team Prefix List Separation (meta_api.cpp)
Registered `say_team` prefix before `say` to prevent prefix list merging. `findPrefix` uses `strncmp` with the prefix's own length, so `"say"` (len 3) matched `"say_team"` causing both to share one list (~199 entries). Now separated: ~119 `say` + ~80 `say_team`.

---

## [2.7.1] - 2026-03-13

### Critical — SP Forward Null Deref (CForward.cpp)
`CSPForward::execute` crashed if `findPluginFast(m_Amx)` returned null (plugin unloaded while forward handle still live). Added null check before dereference.

### Critical — MessageHook_Handler Null Check Order (meta_api.cpp)
Null check on `msg` occurred after `chain->callNext(msg)` — crash if msg was null inside the chain. Moved null check before callNext.

### Critical — Extension Mode Map-Change Memory Leaks (meta_api.cpp)
`KTPAMX_ReloadPlugins` was missing `g_xvars.clear()`, `g_vault.clear()`, and `ClearPluginLibraries()`. Xvar IDs accumulated without dedup each map change (stale cross-plugin variable access). Plugin-registered native trampolines leaked mmap'd memory per map change.

### Critical — DODX `dod_weaponlist` Array OOB (NBase.cpp)
Bounds check used `WEAPONLIST` (hardcoded 71) but the `weaponlist[]` array only has 42 entries. Indices 42-70 accessed uninitialized memory. Replaced with `WEAPONLIST_SIZE` computed from actual array size.

### Critical — Event `parserInit` Off-By-One (CEvent.cpp)
Guard used `msg_type > MAX_AMX_REG_MSG` (should be `>=`). Allowed access one past end of `m_Events[]` array.

### Fixed

#### DODX Shot Double-Counting Disabled (CMisc.cpp)
`CheckShotFired()` button-based shot detection ran in PreThink alongside `CurWeapon` message handler clip-decrement detection. Every shot was counted twice in extension mode, inflating HLStatsX accuracy stats. Disabled button-based path — CurWeapon handler is authoritative in both modes.

#### `SV_CheckConsistencyResponse_RH` Player Guard (meta_api.cpp)
Added `pPlayer->initialized` check before firing `FF_InconsistentFile` forward. Prevents plugin handlers from accessing uninitialized player state during connection handshake.

#### `dodx_give_grenade` Entity Leak (NBase.cpp)
`oldSolid` was captured before `pfnSpawn` which changes `.solid`. Post-touch comparison was always false, so failed pickups never cleaned up the entity. Moved capture to after spawn.

#### `_FORTIFY_SOURCE=2` Debug Build Fix (AMBuildScript)
Moved `-D_FORTIFY_SOURCE=2` into the optimization block. GCC requires `-O1+` for FORTIFY; without it, `-Werror` fails debug builds.

#### `CLogEvent` Truncation Handling (CLogEvent.cpp)
Used full `sizeof(logString)` instead of hardcoded 255. Fixed POSIX truncation detection (returns would-be length, not -1). Removed unnecessary last-character trim.

#### `C_ClientConnect_Post` Bounds Check (meta_api.cpp)
Added ENTINDEX bounds check before `GET_PLAYER_POINTER`. Prevents crash if Metamod passes entity 0 or out-of-range entity.

#### `DODX_OnMsgBegin` gpGlobals Guard (moduleconfig.cpp)
Added null guard on `gpGlobals` before accessing `->maxClients`. Prevents crash if message fires before DODX extension hooks are initialized.

#### `CALMFromFile` sscanf Width (CPlugin.cpp)
`sscanf("%s")` into `pluginName[256]` changed to `"%255s"`.

#### `srvcmd.cpp` strtol Validation (srvcmd.cpp)
`strtol` end-pointer check was dead code (`!pEnd` — strtol never returns NULL). Fixed to check for no-digits-parsed and trailing garbage.

## [2.7.0] - 2026-03-13

### Critical — JIT/ASM32 Re-Enabled
The Pawn JIT compiler and x86 ASM dispatcher were disabled since the initial KTP fork (`AMBuilder` lines 7-9 commented out with "KTP DEBUG" label). All plugins were executing through the slow C interpreter instead of native x86 JIT-compiled code. Re-enabled `JIT`, `ASM32` defines and `amxexecn.asm`, `amxjitsn.asm` assembly files. Significant performance improvement expected for all plugin callbacks.

### Critical — Security Hardening Flags
Added compiler and linker hardening flags to `configure_linux` in `AMBuildScript`:
- `-fstack-protector-strong` — stack canary protection for local buffers
- `-D_FORTIFY_SOURCE=2` — compile-time and runtime bounds checking on libc functions
- `-Wl,-z,relro -Wl,-z,now` — full RELRO (GOT read-only after dynamic linking)

### Critical — Module SDK `rewriteNativeLists` Double-Free (CModule.cpp)
`MNF_OverrideNatives` called more than once (multiple modules across map loads) appended the same index to `m_DestroyableIndexes` without dedup. On `clear()`, the destructor loop called `delete[]` on the same index twice. Added dedup check before appending.

### Critical — `detachReloadModules` Stale Pointers (modules.cpp)
After `detachReloadModules()`, `g_moduleFrameCallbacks` and the three message handler arrays (`g_ModuleMsgBeginHandlers`, `g_ModuleMsgHandlers`, `g_ModuleMsgEndHandlers`) retained function pointers into unmapped `.so` memory. Added `Module_ClearFrameCallbacks()` and `Module_ClearMsgHandlers()` cleanup functions called from `detachReloadModules`.

### Critical — DODX `saveKill`/`saveHit` Bounds Checks (CMisc.cpp)
`wweapon` used as index into `weapons[]`, `weaponsLife[]`, `weaponsRnd[]`, `weaponData[]` without validation. `bbody` (hitgroup) indexed `bodyHits[8]` without bounds check. Added clamping: `wweapon` to `[0, DODMAX_WEAPONS)`, `bbody` to `[0, 7]`.

### Critical — DODX `Client_CurWeapon` Bounds Check (usermsg.cpp)
`iId` from network message used as direct array index into `weaponData[]` and `weapons[]` without range check. Added `break` guard for out-of-range values.

### Critical — `C_ClientCvarChanged` Missing Guard (meta_api.cpp)
`pfnClientCvarChanged` fired `client_cvar_changed` forward without checking `pPlayer->initialized` or `pPlayer->ingame`. Cvar responses during reconnect/map-change could crash plugin handlers. Added `initialized && ingame` guard before `executeForwards`.

### Fixed

#### Pass-Through Hooks Disabled (meta_api.cpp)
`ExecuteServerStringCmd_RH` and `Steam_GSBUpdateUserData_RH` were registered unconditionally but did nothing except call the chain. Every client command went through extra function call overhead for zero functionality. Commented out registration and function definitions.

#### `sscanf` Unbounded Writes (CCmd.cpp, CPlugin.cpp)
`Command::Command()` used `sscanf("%s %s")` into `char[64]` buffers — changed to `"%63s %63s"`. `loadPluginsFromFile` used `"%s"` into `char[256]` — changed to `"%255s"`.

#### `C_StartFrame_Post` Dead Code Guard (meta_api.cpp)
The `g_putinserver` processing block in `C_StartFrame_Post` was dead code in extension mode. Replaced `#if 0` with runtime guard `!g_bRehldsExtensionInit` so it only runs under Metamod.

#### `g_szPreviousMap` Dead Variable Removed (meta_api.cpp)
Written in three places, read nowhere. Removed declaration and all write sites.

#### Module SDK Null/Free Edict Guards (modules.cpp)
`MNF_GetPlayerFrags`, `MNF_GetPlayerHealth`, `MNF_GetPlayerArmor`, `MNF_IsPlayerHLTV` accessed `pPlayer->pEdict->v` without null/free checks. Added guards returning 0 on null or freed edicts.

#### `sprintf` Overflow in `CheckModules` (modules.cpp)
`sprintf(error, ...)` into `char[128]` with no length limit. Changed to `snprintf(error, 128, ...)`.

#### DODX `get_user_wrstats` Wrong Guard (NRank.cpp)
Guard checked `pPlayer->weaponsLife[weapon].shots` (life stats) but function copies from `pPlayer->weaponsRnd[weapon]` (round stats). Changed guard to `weaponsRnd`.

#### DODX `Scoping()` Global vs `this` (CMisc.cpp)
Member function `CPlayer::Scoping()` accessed `mPlayer->current` (global message state pointer) instead of `this->current`. Fixed all three references.

#### DODX `cwpn_dmg` Dead Null Check (NBase.cpp)
`pAtt` dereferenced before null check — guard was unreachable. Removed dead `if(!pAtt) pAtt = pVic` block.

#### Forward Dedup Missing Param Types (CForward.cpp, CForward.h)
Multi-forward dedup matched on name + execType + numParams only. Two forwards with same name/count but different param types would collide. Added `memcmp` on `m_ParamTypes` array to match SP forward dedup behavior.

#### Dual `g_putinserver` Processing Guard (meta_api.cpp)
Both `C_StartFrame_Post` and `SV_Frame_RH` could process the `g_putinserver` queue in extension mode. `C_StartFrame_Post` now guarded to only run under Metamod.

### Build System
- 32-bit architecture check changed from warning to hard `exit 1` (`build_linux.sh`)
- Removed dead deploy blocks for fun/engine/fakemeta modules (`build_linux.sh`)
- Removed fun/engine/fakemeta from CLAUDE.md build output table

## [2.6.18] - 2026-03-12

### Fixed

#### DODX Module - Pdata Detection Log Spam
`DODX_PdataWriteBoth` and `DODX_DetectPdataOffset` called `MF_Log` (synchronous `fprintf`) on every grenade set call during the detection phase. On map load with KTPPracticeMode active and players spawning, this generated dozens of synchronous log writes during an already high-load window. Changed Phase 1 to log once via `MF_PrintSrvConsole`, removed per-call Phase 2 probe logging, and kept only the final detection result output.

#### DODX Module - Stickgrenade-First Detection Failure
`DODX_DetectPdataOffset` only probed handgrenade offsets, but Phase 1 writes go to whichever grenade family was requested. If the first `dodx_set_grenade_ammo` call was for stickgrenades (Axis players), the handgrenade offsets were never written, causing detection to read uninitialized data and defer indefinitely. Now probes both handgrenade and stickgrenade families, scoring across all 6 locations.

#### DODX Module - Tied Score Tiebreaker Simplification
The old consistency tiebreaker compared per-location value equality, but those local variables no longer exist after the multi-family probe rewrite. Simplified to default to +4 on tied scores, which matches the historical Ubuntu 22.04 behavior.

#### Stats Logging - Flush Task Registration in Hookchain Context
`stats_logging.sma` registered its repeating buffer flush task in `plugin_init`, which fires from within a ReHLDS hookchain handler in extension mode. `set_task` with repeating flag intermittently fails to register in this context (~10% failure rate). Moved task registration to `plugin_cfg`, which fires later and outside the hookchain. Without this fix, headshot kill events could accumulate in the buffer and never flush until the next map change.

#### Core AMXX - Dead Code Removal
Removed `KTPAMX_ServerDeactivate()` and `KTPAMX_ServerDeactivatePost()` — superseded by `SV_InactivateClients_RH` hook in v2.6.15 but left in the file. The old functions contained an older disconnect loop that manually zeroed player fields instead of calling `pPlayer->Disconnect()`, creating a maintenance hazard.

## [2.6.17] - 2026-03-11

### Fixed

#### DODX Module - Team Score Zeroed Before Halftime Save

`DODX_OnChangelevel` reset `AlliesScore` and `AxisScore` to 0 before KTPMatchHandler's changelevel hook could read them. This caused `save_first_half_scores()` to always save 0-0, breaking score carry-forward into the second half. Every match since v2.6.15 reported 0-0 at halftime regardless of actual score.

Moved score zeroing from `DODX_OnChangelevel` (pre-changelevel) to `DODX_OnSV_ActivateServer` (post-map-load), so plugin hooks can read the actual scores during the changelevel transition before they're cleared for the new map.

## [2.6.16] - 2026-03-11

### Fixed

#### DODX Module - Pdata Offset Auto-Detection Rewrite

The pdata offset auto-detection for grenade ammo operations failed on first player spawn because the game DLL hadn't initialized the player's private data yet. The old logic required all 3 grenade memory locations to contain matching valid values (1-10), but at spawn time they were uninitialized (all zeros), causing detection to fail silently and lock in the wrong default (+4).

Replaced with a two-phase write-then-verify approach:
- **Phase 1** (first grenade set call): Writes the requested count to BOTH +4 and +5 offsets, ensuring the correct one gets the right value regardless of which is correct
- **Phase 2** (second grenade set call): Reads back from both offsets and scores each by how many of the 3 locations contain valid values (1-10). The higher-scoring offset wins, with a minimum threshold of 2/3
- If neither offset has sufficient data, detection defers and retries on the next grenade operation instead of locking in a wrong answer

This eliminates the need for manual `pdata_offset` configuration in `dodx.ini` — the correct offset is determined automatically based on the actual game DLL binary and server environment.

## [2.6.15] - 2026-03-11

### Fixed

#### Core AMXX - Extension Mode Lifecycle Gaps

`plugin_end` and `client_disconnect` forwards were not firing before map transitions in extension mode. This caused memory leaks and missing cleanup on every map change:
- `modules_callPluginsUnloading()` now called before plugin re-initialization, allowing modules (ReAPI) to clear hookchain vectors that are 100% plugin-owned
- Data handles (Arrays, Tries, DataPacks) properly freed between maps
- HUD sync objects, dynamic admins, and cvar manager state cleaned up
- Grenade and auth caches cleared on reload

#### Core AMXX - Plugin Re-initialization Deduplication

Subsystem registrations accumulated on every map change because `plugin_init` re-ran without clearing prior state. Clearing was unsafe (segfaults) because C++ modules register state during `AMXX_Attach` that must persist. Fixed with dedup-at-registration for all subsystems:
- Commands, SP forwards, multi-forwards, events, log events, messages, menus
- `setCmdType()` changed to return bool, preventing secondary list accumulation
- Result: `plugin_init` flat at ~0.9ms regardless of map changes (was growing to 107ms+)

## [2.6.14] - 2026-03-05

### Fixed

#### Core AMXX - amx_ExecPerf Hot Path Optimization

`amx_ExecPerf()` called `g_plugins.findPluginFast(amx)` on every AMX execution call, even when performance logging was disabled (the default). Moved the plugin lookup inside the `amxmodx_perflog->value > 0.0f` branch so the common path (profiling off) goes straight to `amx_Exec()` with only a single float comparison.

#### Core AMXX - g_putinserver O(n) Removal Replaced with Compact Pattern

`SV_Frame_RH` and `C_StartFrame_Post` both used `g_putinserver.remove(i)` which shifts all remaining elements on every removal — O(n) per removal, O(n²) worst case during peak player joins. Replaced with a single-pass compact pattern: valid entries are written to `writeIdx`, then the vector is resized once at the end. All removals are now O(1).

#### Core AMXX - Extension Mode Missing ClearMenus and FrameAction Cleanup

`KTPAMX_ReloadPlugins()` (extension mode map change) did not call `ClearMenus()` or `g_frameActionMngr.clear()`, causing menu state and frame actions from the previous map to persist. This could lead to stale menu handler references across map changes. Both are now cleared before plugin re-initialization, matching the Metamod mode cleanup path.

#### DODX Module - DODX_OnMsgBegin Missing Bounds Check

`DODX_OnMsgBegin()` indexed into `modMsgs[msg_id]` and `modMsgsEnd[msg_id]` without validating `msg_id` against `MAX_REG_MSGS`. A corrupt or out-of-range message ID could cause an out-of-bounds array read. Added bounds check matching the existing validation in `DODX_OnMessageHandler`.

#### DODX Module - dod_weaponlist Missing wpnID Bounds Check

`dod_weaponlist` native used `wpnID` (params[2]) to index into `weaponlist[]` array without validating it was in range `[0, WEAPONLIST)`. Also added bounds check on `params[1]` before its use as a `weaponlist[]` index. Prevents out-of-bounds reads from plugin calls with invalid weapon IDs.

#### DODX Module - Grenade Tracking Leak on Map Change

`g_grenades` linked list was not cleared in `DODX_OnChangelevel()`. Grenade entries holding edict pointers from the previous map survived the map change, creating stale pointer references. Added `g_grenades.clear()` to the changelevel handler.

#### DODX Module - Team Scores Not Reset on Map Change

`AlliesScore` and `AxisScore` were not reset in `DODX_OnChangelevel()`. Plugins reading `dod_get_team_score()` early on a new map (before the first TeamScore message) would get stale values from the previous map. Both are now zeroed on map change.

#### DODX Module - Buffer Overflow Protection (6 strcpy → strncpy)

Multiple `strcpy` calls in DODX wrote to fixed-size buffers without length validation:
- `CPlayer::Connect()` — `ip[32]` buffer (CMisc.cpp)
- `CPlayer::initModel()` — `modelclass[64]` buffer (CMisc.cpp)
- `register_cwpn` — `name[32]` and `logname[16]` buffers (NBase.cpp)
- `dodx_objective_set_data` — `cap_message[256]`, `model_neutral[256]`, `model_allies[256]`, `model_axis[256]` fields (NCP.cpp)
- `dodx_area_set_data` — `hud_sprite[256]` field (NCP.cpp)

All replaced with `strncpy` + explicit null termination.

#### Core AMXX - Forward String Parameter Double-strlen Eliminated

`CForward::execute()` and `CSPForward::execute()` called `strlen(str)` for `amx_Allot` sizing, then `amx_SetStringOld()` called `strlen()` again internally to copy the string. Replaced `amx_SetStringOld` with an inlined unpacked char-to-cell copy loop using the pre-computed length, eliminating the redundant `strlen` on every string parameter in every forward call.

#### Core AMXX - Task Manager Free-Slot Scan and startFrame Optimizations

Three improvements to `CTaskMngr`:
- **Active count tracking:** Added `m_ActiveCount` to skip `startFrame()` iteration entirely when no tasks are registered (common during warmup/idle periods)
- **Free-slot hint index:** Added `m_FirstFreeHint` so `registerTask()` starts scanning for free slots from the last-known position instead of index 0, reducing O(n) to amortized O(1) for sequential registrations
- **Self-clear tracking:** `startFrame()` now decrements `m_ActiveCount` and updates the free hint when tasks complete and self-clear, keeping the counters accurate without requiring CTask to call back into the manager

#### DODX Module - sendScore Float Precision Fix

`sendScore` was declared as `int` but used as a time comparison against `gpGlobals->time` (float). The `(int)` cast at assignment truncated the target time, causing the score forward to fire with 0–1.25s delay instead of a consistent 0.25s. Changed `sendScore` from `int` to `float` and removed the truncating cast.

#### DODX Module - CHECK_PLAYERRANGE Rejects Index 0

`CHECK_PLAYERRANGE` macro allowed player index 0 (the world entity), which would access `players[0]` — a summary/unused slot, not a real player. Changed the lower bound check from `x < 0` to `x < 1`.

#### DODX Module - loadRank Buffer Overflow Protection

`RankSystem::loadRank()` read player name and unique ID from the rank file into fixed 64-byte buffers without clamping the length read from file. A corrupted rank file with a length field ≥64 would overflow the buffer. Added length clamping to `sizeof(buffer) - 1` and explicit null termination after each read.

## [2.6.13] - 2026-03-04

### Fixed

#### Core AMXX - CTaskMngr Use-After-Free on Changelevel During Task Callback

`CTaskMngr::startFrame()` iterates tasks and calls `executeIfRequired()`, which runs plugin callbacks. If a plugin callback triggers a synchronous changelevel (via `server_cmd` + `server_exec`), `KTPAMX_ReloadPlugins()` calls `g_tasksMngr.clear()` which destroys the `m_Tasks` vector — while the executing task's `CTask::executeIfRequired()` is still on the call stack. When execution returns, `CTask::clear()` at line 148 calls `delete[]` on a dangling `m_pParams` pointer, crashing with `free(): invalid pointer`.

- Added `m_bInStartFrame` / `m_bDeferredClear` flags to `CTaskMngr`
- When `clear()` is called during `startFrame()`, tasks are individually cleared (params freed, marked free) but the vector is NOT destroyed
- `startFrame()` breaks iteration on deferred clear, then destroys the vector after the loop exits safely
- The executing task returns to `executeIfRequired()`, sees `isFree() == true` at line 135, and returns without double-freeing
- Confirmed via gdb analysis of New York 2 core dump (2026-03-04): crash at `CTask.cpp:66` during `startFrame` → `executeIfRequired` → `clear`

#### Core AMXX - New Menu Handler Use-After-Free

In both Metamod and extension mode `ClientCommand` handlers, the `pMenu` pointer was used after `executeForwards()` without re-validation. If a plugin's menu callback destroyed the menu (via `menu_destroy`), `pMenu` became a dangling pointer.

- **MENU_BACK/MENU_MORE paths:** After `executeForwards(pMenu->pageCallback)`, re-validate with `get_menu_by_id(menu)` before calling `pMenu->Display()`
- **Normal item path:** Capture `pMenu->func` into local `menuFunc` before `executeForwards()`, preventing access to potentially freed memory
- Applied to both Metamod (`C_ClientCommand`) and extension mode (`SV_ClientCommand_RH`) code paths

## [2.6.12] - 2026-03-03

### Fixed

#### Core AMXX - Forward Execute Invalid Pointer Crash Prevention

`CForward::execute()` and `CSPForward::execute()` in `CForward.cpp` only checked for NULL string pointers before calling `strlen()`. When a forward parameter type mismatch caused a cell value (e.g., player index `1`) to be reinterpreted as `const char*`, the resulting pointer `0x1` passed the NULL check but crashed on `strlen()`.

- Both execute methods now reject pointers below `0x1000` (first page, always unmapped on Linux)
- Logs a WARNING with forward name, parameter index, function ID, and the bad pointer value for diagnosis
- Defaults to empty string instead of crashing
- STRINGEX cleanup paths also guarded to prevent crash when copying back to an invalid address
- Confirmed via gdb analysis of 2 Atlanta core dumps (2026-03-02): both crashed at `CForward.cpp:282` with `str = 0x1`

#### Core AMXX - SP Forward Free List Reuse Bug

Both `registerSPForward()` overloads in `CForward.cpp` had a bug where the free list entry was popped AFTER an early-return check. When `pForward->Set()` succeeded but `getFuncsNum() == 0`, the function returned `-1` without popping from the free list. The slot was left with `isFree = false` (set by `Set()`) but still queued in `m_FreeSPForwards`, causing the slot to be reused later with potentially stale parameter types.

- Moved `m_FreeSPForwards.pop()` before the early-return check
- On failed registration, properly re-marks the slot as free and pushes it back to the free list

## [2.6.11] - 2026-02-25

### Fixed

#### DODX Module - Missing pvPrivateData Null Checks

`dodx_set_user_class` and `dodx_set_user_team` natives accessed `pEdict->pvPrivateData` without null-checking it first, inconsistent with other KTP natives (grenade, noclip, teamname) that properly validate before access.

- `dodx_set_user_class` — Added `|| !pPlayer->pEdict->pvPrivateData` guard
- `dodx_set_user_team` — Added `|| !pPlayer->pEdict->pvPrivateData` guard

#### DODX Module - CRank IP Lookup Infinite Loop (Stock AMXX Bug)

`CRank.cpp:findEntryInRank()` with IP-based ranking had `a = a->prev` inside the `strncmp` match block only. When `strncmp` didn't match (common case), the loop variable never advanced, causing an infinite loop. Moved `a = a->prev` outside the conditional so the linked list always advances.

This is a stock AMX Mod X bug. Does not affect KTP production (rank system is skipped in extension mode) but fixed for correctness.

#### Core AMXX - SP Forward Dedup Parameter Type Mismatch (Crash Fix)

Both `registerSPForward` overloads in `CForward.cpp` matched on `amx + func/name` only, ignoring `numParams` and `paramTypes`. When the same Pawn function was registered as both a menu callback (FP_CELL params) and a curl/discord callback (FP_STRING params), the dedup returned the wrong forward handle. Integer values (e.g., menu selection `1`) were then cast to `const char*` and passed to `strlen()`, causing a segfault at address `0x1` in `CSPForward::execute`.

- Both overloads now compare `numParams` and `paramTypes` via `memcmp` in addition to `amx + func/name`
- Fixes 4 confirmed production crashes (3x NY, 1x ATL) on 2026-02-27

#### Core AMXX - C_ClientCvarChanged Null Guard

`C_ClientCvarChanged` called `GET_PLAYER_POINTER(pEntity)` without validating `pEntity`. Added null check, `FNullEnt` check, and player index range validation before accessing the player array. Uses `GET_PLAYER_POINTER_I` with validated index instead of raw `GET_PLAYER_POINTER` macro.

#### DODX Module - Debug Ammo Dump Out-of-Bounds Read

`dodx_debug_dump_ammo` scanned pvPrivateData offsets 0–400 (1600 bytes), well beyond the ~700 byte DoD player private data structure. Reduced scan range to 0–175 (700 bytes) to stay within safe bounds.

### Changed

#### Shared Include - ktp_discord.inc v1.3.2

- Fixed duplicate audit messages when `discord_channel_id_admin` matches an audit channel ID — added `_ktp_discord_audit_add()` dedup helper
- Removed `g_ktpDiscordTempFile` dead code (unused since v1.1.0, 128 cells freed per plugin)
- Changed `containi` to `contain` for audit key matching (keys already lowercased)

---

## [2.6.10] - 2026-02-17

### Fixed

#### Extension Mode Subsystem Re-Registration Leak

In extension mode, `KTPAMX_ReloadPlugins()` fires `plugin_init` on every map change without clearing subsystem registrations. Each map change re-registered all commands, forwards, events, log events, messages, and menu commands — causing linear growth in plugin_init time (~2ms/map, reaching 100ms+ after 50 maps).

**Two-pronged fix:**

1. **Module cleanup callback** — Call `modules_callPluginsUnloading()` before `plugin_init` in `KTPAMX_ReloadPlugins()`. This notifies modules (e.g., KTP-ReAPI) to clear plugin-owned state like hookchain vectors before plugins re-register them.

2. **Registration-time deduplication** — All AMXX subsystems now detect duplicate registrations and return existing handles instead of allocating new entries:

| Subsystem | Dedup Key | File |
|-----------|-----------|------|
| Commands (`CmdMngr`) | plugin + command line | `CCmd.cpp` |
| SP Forwards (`CForwardMngr`) | AMX + function index/name | `CForward.cpp` |
| Multi-Forwards (`CForwardMngr`) | function name + exec type + param count | `CForward.cpp` |
| Events (`EventsMngr`) | plugin + function + message ID | `CEvent.cpp` |
| Log Events (`LogEventsMngr`) | plugin + function | `CLogEvent.cpp` |
| Messages (`MessageHooks`) | message ID + function | `messages.h` |
| Menu Commands (`MenuMngr`) | plugin + function + menu keys | `CMenu.cpp` |

3. **`setCmdType()` guard** — Changed return type from `void` to `bool`. Returns `false` if command type bits are unchanged, preventing duplicate entries in secondary command lists and redundant `REG_SVR_COMMAND` engine calls.

**Result:** plugin_init time is now flat at ~0.9ms regardless of map change count (was 107ms+ at 55 map changes — 120x improvement).

**Technical note:** Subsystem clearing (e.g., `g_commands.clear()`) is NOT safe because C++ modules register state once during `AMXX_Attach` — clearing subsystems destroys module state and causes delayed segfaults. Dedup-at-registration is the correct approach.

---

## [2.6.9] - 2026-02-01

### Added

#### DODX Module - Runtime Pdata Offset Detection

Auto-detection of Linux pdata offsets for grenade ammo manipulation:

- **Ubuntu 22.04 and older** - Uses +5 offset adjustment
- **Ubuntu 24.04 and newer** - Uses +4 offset adjustment
- **Auto-detection on first spawn** - Probes memory at both offsets to find valid grenade count
- **No recompilation needed** - Works across Ubuntu versions automatically

**New Globals:**
- `g_iLinuxPdataOffsetAdjust` - Current offset adjustment (4 or 5)
- `g_bPdataOffsetDetected` - Whether detection has run

**New Function:**
- `DODX_DetectPdataOffset(edict_t*)` - Probes player pdata to detect correct offset

**Detection Strategy:**
1. Look for value 1-10 at expected grenade offset
2. Check if same value appears at all 3 redundant offsets (they should match)
3. If +4 matches, use +4; if +5 matches, use +5; otherwise default to +4

**Use Case:** Denver bare-metal runs Ubuntu 24.04, Atlanta runs Ubuntu 22.04. This eliminates the need for separate binaries.

#### DODX Module - New Grenade Natives

- **`dodx_strip_grenade(id, grenade_type)`** - Remove grenade from player and clear ammo slots
  - Clears all 3 ammo slots for the specified grenade type
  - Returns 1 on success, 0 on failure

- **`dodx_debug_dump_ammo(id)`** - Debug utility to dump pdata ammo offsets
  - Scans player pdata for values 1-10 (potential grenade counts)
  - Shows current offset adjustment and expected offsets
  - Useful for debugging offset issues on new OS versions

---

## [2.6.8] - 2026-01-31

### Added

#### Extension Mode Header Stubs
Complete Metamod-free compilation support for third-party modules:

**amxmodx/amxmodx.h:**
- Added Metamod enum stubs (`PLUG_LOADTIME`, `PL_UNLOAD_REASON`)
- Added `hudtextparms_t` struct definition
- Added engine function macros (`INDEXENT`, `VARS`, `IS_DEDICATED_SERVER`, etc.)
- Added cvar macros (`CVAR_GET_POINTER`, `CVAR_REGISTER`, etc.)
- Added info key macros (`GET_INFO_KEY_BUFFER`, `INFO_KEY_VALUE`, etc.)
- Added game DLL function wrapper stubs (`MDLL_Spawn`, etc.)

**public/sdk/amxxmodule.h:**
- Mirror stub definitions for third-party module compilation
- Enables modules like amxxcurl to compile without Metamod SDK headers

**amxmodx/fakemeta.cpp:**
- Added `#ifndef USE_METAMOD` guards for extension mode
- Returns early when Metamod unavailable (no-op instead of crash)

#### Docker Build Support
- `Dockerfile` - Ubuntu 22.04 build environment for glibc 2.35 compatibility
- `docker-build.sh` - Automated Docker build script

### Fixed

- **Module compilation without Metamod** - Third-party modules no longer require Metamod SDK headers when `USE_METAMOD` is not defined

---

## [2.6.7] - 2026-01-24

### Added

#### DODX Module - Pre-Damage Forward
New forward for modifying damage before it's applied:

- **`dod_damage_pre(attacker, victim, damage, wpnindex, hitplace, TA)`** - Fires before `client_damage`
  - Return a lower damage value (0 to damage-1) to reduce damage taken
  - Return 0 to completely block the damage
  - Return original damage (or higher) for no modification
  - **Health message sync** - Automatically sends Health message to victim's HUD after heal-back
  - Stats tracking uses the effective (modified) damage value

**Use Case:** KTPPracticeMode uses this to reduce teammate grenade damage for practice sessions.

#### DODX Module - Give Grenade Native
New native for giving grenades to players (extension mode compatible):

- **`dodx_give_grenade(id, grenade_type)`** - Give a grenade to a player
  - `DODW_HANDGRENADE` (13) - US hand grenade
  - `DODW_STICKGRENADE` (14) - German stick grenade
  - `DODW_MILLS_BOMB` (36) - British Mills bomb
  - Creates weapon entity and touches it to the player
  - Returns 1 on success, 0 on failure

**Use Case:** KTPPracticeMode uses this to give grenades during practice mode.

#### DODX Module - Player Manipulation Natives
New natives ported from dodfun module for extension mode compatibility:

**Class/Team:**
- **`dodx_set_user_class(id, classId)`** - Set player class (1-6, or 0 for random)
- **`dodx_set_user_team(id, teamId, refresh=1)`** - Set player team (1=Allies, 2=Axis, 3=Spectators)
  - Kills player, sets random class
  - `refresh=1` broadcasts team change to all clients

**Position/Angles:**
- **`dodx_get_user_origin(id, Float:origin[3])`** - Get player position
- **`dodx_set_user_origin(id, Float:origin[3])`** - Teleport player
- **`dodx_get_user_angles(id, Float:angles[3])`** - Get player view angles
- **`dodx_set_user_angles(id, Float:angles[3])`** - Set player view angles (includes fixangle)

**Use Case:** These enable player state save/restore during hostname broadcast operations where the server briefly respawns players.

**New Private Data Offsets (CMisc.h):**
- `STEAM_PDOFFSET_CLASS` (367 + Linux offset) - Player class
- `STEAM_PDOFFSET_RCLASS` (368 + Linux offset) - Random class flag

### Fixed

#### Multi-Victim Grenade Damage
- **Freed entity handling** - Grenade entities can be freed after damaging the first victim but before subsequent victims are processed
- **Solution** - Check `enemy->free` flag and fall back to grenade lookup table when entity is freed
- **Result** - Grenade damage now correctly attributes to the thrower for all victims

---

## [2.6.6] - 2026-01-23

### Added

#### DODX Module - AmmoX HUD Sync Native
New native for updating client HUD ammo display after modifying grenade ammo:

- **`dodx_send_ammox(id, ammo_slot, count)`** - Send AmmoX message to update client HUD
  - `ammo_slot=9` for hand grenade / Mills bomb
  - `ammo_slot=11` for stick grenade
  - `count` clamped to 0-254 range
  - Returns 1 on success, 0 on failure

**Use Case:** After calling `dodx_set_grenade_ammo()`, the server-side ammo is updated but the client HUD still shows the old value. Call `dodx_send_ammox()` to sync the client's ammo display.

**Why a native?** AMX Mod X `message_begin()` / `emessage_begin()` crash in extension mode for certain message types. This native uses the engine's `MESSAGE_BEGIN` directly from C++ which works correctly.

**Plugins using this native:**
- KTPGrenadeLoadout - HUD sync after setting spawn grenades
- KTPPracticeMode - HUD sync after refilling grenades

---

## [2.6.5] - 2026-01-23

### Added

#### DODX Module - Noclip Native
New native for player noclip control (ported from fun module for extension mode compatibility):

- **`dodx_set_user_noclip(id, noclip)`** - Set player noclip mode
  - `noclip=0` disables noclip (MOVETYPE_WALK)
  - `noclip=1` enables noclip (MOVETYPE_NOCLIP)
  - Returns 1 on success, 0 on failure

**Use Case:** KTPPracticeMode uses this for the `.noclip` command without requiring the fun module (which needs Metamod).

---

## [2.6.4] - 2026-01-22

### Added

#### DODX Module - Grenade Ammo Natives
New natives for grenade ammo manipulation (extension mode compatible, no Metamod/dodfun required):

- **`dodx_set_grenade_ammo(id, grenade_type, count)`** - Set grenade count for a player
  - Grenade types: `DODW_HANDGRENADE` (13), `DODW_STICKGRENADE` (14), `DODW_MILLS_BOMB` (36)
  - Count clamped to 0-10 range
  - Hand grenade and Mills bomb share the same ammo pool
- **`dodx_get_grenade_ammo(id, grenade_type)`** - Get current grenade count
  - Returns current count or 0 on failure

**New Defines (dodx.h):**
- `PDOFFSET_AMMO_HANDGRENADE_1/2/3` - Private data offsets for hand grenade/Mills bomb ammo
- `PDOFFSET_AMMO_STICKGRENADE_1/2/3` - Private data offsets for stick grenade ammo
- Linux offsets have +5 adjustment per DoD convention

**Use Case:** KTPGrenadeLoadout and KTPPracticeMode plugins use these for grenade customization.

### Fixed

#### SV_CheckConsistencyResponse Hook (Extension Mode)
- **Inverted condition bug** - Hook was triggering forward for CONSISTENT files instead of INCONSISTENT
  - Bug: `if (!result && ...)` fired when `result=false` (file matched)
  - Fix: `if (result && ...)` fires when `result=true` (file mismatched)
- **Return value semantics** - Clarified and fixed return values
  - Hook returns `FALSE` = file OK (allow player)
  - Hook returns `TRUE` = file bad (kick player)
  - Forward returns `1` (PLUGIN_HANDLED) = allow player to stay
- **Model checking now works** - `fc_checkmodels 1` correctly kicks players with modified models

#### force_unmodified() Timing (Extension Mode)
- **Root cause** - `ENGINE_FORCE_UNMODIFIED` only works during spawn/precache phase
- **Solution** - Added `PF_precache_model_I` hook to initialize AMXX during precache
  - Full AMXX init (modules, plugins, hooks) runs on first precache call
  - `plugin_precache` forward executes so plugins can call `force_unmodified()`
  - Force lists processed with `ENGINE_FORCE_UNMODIFIED` while still in precache phase
  - `plugin_init`/`plugin_cfg` deferred to `SV_ActivateServer` (game state not ready during precache)
- **Map change fix** - Reset `g_bExtPrecacheProcessed` and clear force lists in `SV_InactivateClients`
  - Without this, `plugin_precache` wouldn't fire on subsequent maps

### Technical

**New Global Variables:**
- `g_bExtPrecacheProcessed` - Tracks if precache hooks processed force lists this map
- `g_bInitDuringPrecache` - Tracks if AMXX init was called during precache phase

**New Hook:**
- `PF_precache_model_I` - Fires during engine precache, triggers early AMXX initialization

---

## [2.6.3] - 2026-01-06

### Added

#### ktp_discord.inc v1.2.0 - Draft Channel Support

- **`KTP_DISCORD_CHANNEL_DRAFT`** - New channel type constant (value 5) for draft match Discord posts
- **`discord_channel_id_draft`** - New config key in discord.ini for draft channel ID
- **`g_ktpDiscordChannelDraft`** - Storage variable for draft channel
- **Draft channel getter** - `ktp_discord_get_channel(KTP_DISCORD_CHANNEL_DRAFT, ...)` returns draft channel (no fallback)

---

## [2.6.2] - 2025-12-31

### Added

#### DODX Module - New Natives for Score Broadcasting

Two new natives for scoreboard manipulation:

- **`dodx_broadcast_team_score(team, score)`** - Broadcast TeamScore message to all clients
  - Sets gamerules score AND sends TeamScore message in one operation
  - Avoids server crashes that occurred with AMX message natives
  - Used by KTPMatchHandler for 2nd half score restoration
  - Returns 1 on success, 0 on failure

- **`dodx_set_scoreboard_team_name(team, const name[])`** - Set custom team name on scoreboard
  - Sends TeamInfo message to all clients for players on specified team
  - May override hardcoded "Allies"/"Axis" display on client scoreboard
  - Returns number of players updated

#### ktp_discord.inc Cleanup
- Removed unused `g_ktpDiscordConfigLoaded` variable

---

## [2.6.1] - 2025-12-26

### Changed

#### ktp_discord.inc v1.1.0
Major rewrite of Discord integration include:

- **AMXX curl module** - Switched from `server_cmd("curl...")` to proper AMXX curl module
  - `server_cmd()` cannot execute shell commands on Linux servers
  - Now uses `curl_easy_init()`, `curl_easy_perform()` with async callbacks
- **Fixed JSON field names** - Match Discord Relay API expectations
  - `channel_id` → `channelId`
  - `payload.embeds` → `embeds` (top level)
- **Added curl cleanup** - Proper `curl_easy_cleanup()` and `curl_slist_free_all()` in callback
- **Debug logging** - Added `log_amx()` calls for troubleshooting Discord issues

#### reapi_engine_const.inc
- **RH_SV_Rcon hook** - Added enum constant for new KTP-ReHLDS RCON audit hook
  - Parameters: `(const command[], const from_ip[], bool:is_valid)`
  - Used by KTPAdminAudit v2.2.0 for RCON command logging

---

## [2.6.0] - 2025-12-21

### Added

#### New Native: ktp_drop_client
New native for dropping clients via ReHLDS API, bypassing blocked kick console command:

**New Native:**
- **`ktp_drop_client(id, const reason[] = "")`** - Drop client using ReHLDS DropClient API
  - Bypasses blocked kick command in KTP ReHLDS
  - Works in extension mode (no Metamod required)
  - Requires ReHLDS API to be available
  - Returns 1 on success, 0 on failure

**Use Case:**
- KTPAdminAudit uses this to execute kicks after menu-based admin approval
- Allows kick functionality when console `kick` command is blocked at engine level

#### New Include: ktp_discord.inc
Shared Discord integration include for KTP plugins:

**Features:**
- Common Discord configuration loading from `discord.ini`
- Audit channel ID retrieval
- Shared webhook/relay integration pattern

**Plugins using this include:**
- KTPAdminAudit
- KTPCvarChecker
- KTPFileChecker
- KTPMatchHandler

### Technical Details
- Native implemented in `amxmodx.cpp`
- Uses `g_RehldsApi->GetFuncs()->DropClient()` for direct client drop
- Include file location: `plugins/include/ktp_discord.inc`

---

## [2.5.1] - 2025-12-20

### Added

#### DODX Module - Player Team Name Native
New native for setting player team names in private data (extension mode compatible):

**New Native:**
- **`dodx_set_pl_teamname(id, szName[])`** - Set player's team name in private data
  - Affects server-side logging (team name in kill logs, etc.)
  - Works in extension mode (no Metamod required)
  - Max 15 characters + null terminator
  - Note: Does NOT affect scoreboard (DoD client hardcodes "Allies"/"Axis")

**New Defines (dodx.h):**
- `STEAM_PDOFFSET_TEAMNAME` - Player private data offset for team name (1400 Windows, 1405 Linux)
- `STEAM_PDOFFSET_SCORE` - Player score offset
- `STEAM_PDOFFSET_DEATHS` - Player deaths offset

**New Message Registration:**
- `gmsgTeamInfo` - For potential future scoreboard refresh functionality

### Technical Details
- Native implemented in `NBase.cpp`
- Uses same offsets as dodfun module for compatibility
- 16-byte null-padded copy to match engine expectations

---

## [2.5.0] - 2025-12-19

### Added

#### HLStatsX Integration
New DODX natives for match-based statistics tracking with KTPMatchHandler:

**New Natives:**
- **`dodx_flush_all_stats()`** - Fire `dod_stats_flush` forward for all connected players
  - Allows flushing warmup stats before match starts
  - Returns number of players flushed
- **`dodx_reset_all_stats()`** - Reset all accumulated stats for all players
  - Clears weapons[], attackers[], victims[], weaponsLife[], weaponsRnd[], life, round
  - Call after flushing to start fresh for match
- **`dodx_set_match_id(matchId[])`** - Set match ID for stats correlation
  - When set, weaponstats log lines include `(matchid "xxx")` property
  - Pass empty string to clear match context
- **`dodx_get_match_id(output[], maxlen)`** - Get current match ID

**New Forward:**
- **`dod_stats_flush(id)`** - Called by `dodx_flush_all_stats()` for each player
  - stats_logging.sma registers for this to log pending weaponstats

#### stats_logging.sma Updates
- **Match ID support** - All log lines include `(matchid "xxx")` when match ID is set
- **`dod_stats_flush` handler** - Logs weaponstats on demand (for warmup flush)
- **`log_player_stats()` stock** - Refactored from client_disconnected for reuse

### Technical Details

**Intended workflow for KTPMatchHandler:**
1. During warmup: stats accumulate normally
2. Match start: `dodx_flush_all_stats()` → logs warmup stats without match ID
3. Match start: `dodx_reset_all_stats()` → clears stats for fresh match
4. Match start: `dodx_set_match_id("KTP-1234567890-dod_charlie")` → sets context
5. During match: stats accumulate with match ID
6. Match end: Stats logged on disconnect include match ID
7. Match end: `dodx_set_match_id("")` → clears context for warmup

---

## [2.4.0] - 2025-12-16

### Added

#### DODX Extension Mode - Complete Rewrite
The DODX module has been extensively rewritten for full extension mode support:

**New ReHLDS Hook Handlers:**
- `DODX_OnPlayerPreThink` - Main stats tracking loop (replaces `FN_PlayerPreThink_Post`)
- `DODX_OnClientConnected` - Player connection handling (replaces `FN_ClientConnect_Post`)
- `DODX_OnSV_Spawn_f` - Player spawn handling (replaces `FN_ClientPutInServer_Post`)
- `DODX_OnSV_DropClient` - Player disconnect handling (replaces `FN_ClientDisconnect`)
- `DODX_OnChangelevel` - Pre-changelevel cleanup to prevent stale pointer crashes
- `DODX_OnTraceLine` - Hit detection and aiming (replaces `TraceLine_Post`)
- `IMessageManager` hooks for 16 game message types

**Shot Tracking via Button State:**
- Tracks weapon shots via IN_ATTACK button monitoring in PreThink
- Detects rising edge (new shots) and held attack (automatic weapons)
- Per-weapon fire rate delays for accurate shot counting:
  - MG42: 0.05s | .30 cal, MG34, Bren: 0.08s
  - SMGs (Thompson, MP40, MP44, Sten): 0.1s
  - Semi-auto/bolt rifles: 0.5s (rising edge only)
  - Pistols: 0.3s (rising edge only)
- New CPlayer fields: `oldbuttons`, `lastShotTime`, `nextShotTime`

#### ENTINDEX_SAFE Implementation
- **New inline function** `ENTINDEX_SAFE(edict_t*)` uses pointer arithmetic instead of engine calls
- **New global** `g_pFirstEdict` cached in `ServerActivate_Post` for safe entity index calculation
- **Prevents crashes** from calling engine functions during ReHLDS hooks
- `GET_PLAYER_POINTER` macro updated to use `ENTINDEX_SAFE`

#### Server Active Flag
- **New global** `g_bServerActive` tracks whether server is in valid state for processing
- Set to `true` in `ServerActivate_Post`, `false` in `ServerDeactivate` and `OnChangelevel`
- Prevents message hooks from using stale pointers during map changes

#### Module SDK Extensions
New functions for modules to access engine resources in extension mode:
- **`MF_GetEngineFuncs()`** - Returns pointer to engine function table
- **`MF_GetGlobalVars()`** - Returns pointer to gpGlobals
- **`MF_GetUserMsgId(name)`** - Look up message ID by name (works in extension mode)
- **`MF_RegModuleMsgHandler()`** - Register module message handler callbacks
- **`MF_UnregModuleMsgHandler()`** - Unregister module message handler callbacks
- **`MF_RegModuleMsgBeginHandler()`** - Register message begin handler

#### DODX Deferred Initialization
- Cvar registration moved from `OnAmxxAttach` to `OnPluginsLoaded` (engine not ready earlier)
- Message ID lookup via `MF_GetUserMsgId` instead of engine calls
- Player initialization via PreThink hook (lazy initialization on first frame)

### Fixed

#### Stats Native Safety Hardening
All DODX stats natives now have comprehensive safety checks:
- `gpGlobals` NULL check (can be NULL during map change)
- Player index range validation
- `pEdict` and `pEdict->free` checks before access
- `pPlayer->rank` NULL checks (rank system not used in extension mode)

**Hardened natives:**
- `get_user_astats`, `get_user_vstats`
- `get_user_wstats`, `get_user_wlstats`, `get_user_wrstats`
- `get_user_stats`, `get_user_lstats`, `get_user_rstats`
- `reset_user_wstats`

#### CHECK_PLAYER Macro Rewrite
- Now uses `players[]` array directly instead of `MF_IsPlayerIngame`/`MF_GetPlayerEdict`
- Checks `pEdict->free` before calling `FNullEnt()`
- Prevents crashes when player edict is freed during disconnect

#### TraceLine Hook Safety
- Added `g_bServerActive` and `g_pFirstEdict` checks
- Added `ptr` NULL validation
- Added `pEdict->free` checks for all edict accesses
- Uses `ENTINDEX_SAFE` for all index calculations

#### ServerDeactivate Safety
- Clears `g_bServerActive` and `g_pFirstEdict` at start of function
- Added `gpGlobals` NULL check
- Added `maxClients` range validation with fallback

#### Log File Handling
- Removed `log on` call from stats_logging.sma that caused log rotation
- Logging should be enabled via `sv_logfile 1` in server.cfg only

### Changed

#### Debug Logging Cleanup
- Removed all `[DODX DEBUG]` and `[KTPAMX DEBUG]` statements
- Removed debug counters and tracking variables
- Cleaned up verbose initialization logging

#### Startup Message Cleanup
Removed verbose messages, kept only essential operational output:
- Kept: `[KTP AMX] ReHLDS extension mode detected...`
- Kept: `[DODX] Running in ReHLDS extension mode.`
- Kept: `KTP AMX initialized as ReHLDS extension (no Metamod)`
- Kept: `[KTP AMX] Loaded X plugin(s).`

---

## [2.3.0] - 2025-12-14

### Added

#### DODX Extension Mode Fully Functional
- **PF_TraceLine hook** - Hit detection and aiming statistics now work in extension mode
  - POST hook only - reads trace results without affecting gameplay
  - Safe for wallpen (doesn't interfere with wallbang detection)
- **All 4 DODX hooks now active** in extension mode:
  - `SV_PlayerRunPreThink` - Stats tracking loop
  - `PF_changelevel_I` - Pre-changelevel cleanup
  - `PF_TraceLine` - Hit detection/aiming
  - `IMessageManager` - 16 message hooks for game stats

### Fixed

#### stats_logging.sma Disconnect Crash
- **Root cause**: `get_user_wstats` called during `client_disconnected` crashed because the player's edict was already marked as free
- **Solution**: Hardened `CHECK_PLAYER` macro in `dodx.h` to check `edict->free` before calling `FNullEnt()`
- **Result**: stats_logging.sma now works correctly for end-of-round logging

#### stats_logging.sma Verified Working
- **Tested and confirmed**: Plugin logs `weaponstats`, `weaponstats2`, `time`, and `latency` on disconnect
- **Log output**: Correctly written to HLDS log files for stats parsers
- **Startup fix**: Added `set_task(1.0, "enable_logging")` to force `log on` after server startup

#### DODX Safety Hardening
- **ENTINDEX_SAFE conversion** - All raw `ENTINDEX()` calls converted to `ENTINDEX_SAFE()` using pointer arithmetic
- **pEdict access hardening** - All pEdict accesses now have `if (!pEdict || pEdict->free)` guards
- **Prevents crashes** from stale or invalid edict pointers during map changes and player disconnects

### Technical Details

#### CHECK_PLAYER Macro Fix (dodx.h)
Before:
```cpp
if (!MF_IsPlayerIngame(x) || FNullEnt(MF_GetPlayerEdict(x)))
```
After:
```cpp
edict_t* _pEdict = MF_GetPlayerEdict(x);
if (!MF_IsPlayerIngame(x) || !_pEdict || _pEdict->free || FNullEnt(_pEdict))
```

#### ENTINDEX_SAFE Implementation (dodx.h)
```cpp
inline int ENTINDEX_SAFE(const edict_t *pEdict) {
    if (!pEdict || !g_pFirstEdict)
        return 0;
    return static_cast<int>(pEdict - g_pFirstEdict);
}
```

---

## [2.2.0] - 2025-12-08

### Added

#### Extension Mode Event Support
- **`register_event` in extension mode** - Events now work via KTPReHLDS IMessageManager integration
  - `MessageHook_Handler` parses message parameters and fires AMXX event callbacks
  - Hooks installed on-demand when plugins call `register_event`
- **`register_logevent` in extension mode** - Log events work via AlertMessage hookchain
  - Filters `at_logged` messages and fires log event handlers
  - Also triggers `plugin_log` forward

#### Module API for Extension Mode
- `MF_IsExtensionMode()` - Check if running without Metamod
- `MF_GetRehldsApi()` - Access ReHLDS API from modules
- `MF_GetRehldsHookchains()` - Access ReHLDS hookchains
- `MF_GetRehldsFuncs()` - Access ReHLDS functions
- `MF_GetRehldsServerData()` - Access ReHLDS server data
- `MF_GetRehldsMessageManager()` - Access IMessageManager
- `MF_GetGameDllFuncs()` - Access game DLL functions

#### Module Compatibility Testing
- **amxxcurl**: Confirmed working in extension mode (uses `MF_RegModuleFrameFunc`)
- **ReAPI**: Confirmed working in extension mode (has dedicated extension support)
- **DODX**: Extension hooks added but disabled due to crashes (`#if 0`)
- **SQLite**: Crashes in extension mode (Metamod hooks incompatible)

### Changed
- Default module suffix changed from `_amxx` to `_ktp`
- Module loader now recognizes both `_amxx` and `_ktp` suffixes

### Fixed
- `getEventId()` now works in extension mode using `REG_USER_MSG` lookup

### Technical Details

#### IMessageManager Integration
KTPReHLDS 3.16+ provides `IMessageManager` for intercepting network messages without Metamod. KTPAMXX now:
1. Calls `RehldsMessageManager->registerHook(msg_id, handler)` per message type
2. `MessageHook_Handler` parses `IMessage` parameters (byte, short, long, float, string)
3. Calls `g_events.parseValue()` and executes registered event handlers

#### AlertMessage Hookchain
New `AlertMessage` hookchain in KTPReHLDS provides pre-formatted log strings:
1. Hook fires with `ALERT_TYPE` and formatted message
2. KTPAMXX filters for `at_logged` type
3. Passes to `g_logevents` for parsing and execution

---

## [2.1.0] - 2025-12-06

### Added

#### New ReHLDS Hooks for Extension Mode
- **SV_ClientCommand hookchain** - Enables `register_clcmd`, menu systems, and `client_command` forward in extension mode
- **SV_InactivateClients hookchain** - Proper map change deactivation with `plugin_end` and `client_disconnect` forwards
- **SV_Spawn_f hookchain** - Client reinitialization after map change for `client_connect` and `client_putinserver` forwards

#### Map Change Support (Extension Mode)
- Clients now persist through map changes without disconnection
- All AMXX forwards (`plugin_init`, `plugin_cfg`, `client_connect`, `client_putinserver`) fire correctly on new maps
- Proper `plugin_end` and `client_disconnect` forwards during map transition

#### Client Command Processing (Extension Mode)
- Chat commands (`/start`, `.start`, etc.) now work in extension mode
- Menu selections (`menuselect 1-9`) properly handled
- `register_clcmd` and `register_menucmd` fully functional

### Fixed

- **SV_Spawn_f hook registration** - Function existed but was never registered, causing map change reconnect issues
- **Vtable alignment** - Fixed mismatch between KTPAMXX and KTPReHLDS headers (added 20+ missing virtual methods to IRehldsHookchains)
- **Debug logging cleanup** - Removed all debug `AMXXLOG_Log` statements from production code

### Changed

- **rehlds_api.h** - Updated to match KTPReHLDS vtable layout with all hookchain methods
- **mod_rehlds_api.cpp** - Updated for new API structure
- Removed deprecated debug logging from CForward.cpp, CMisc.cpp, CTask.cpp, amxmodx.cpp, cvars.cpp, meta_api.cpp

### Technical Details

#### New Hook Registrations (Extension Mode)
- `SV_ClientCommand` - Client command processing for chat commands and menus
- `SV_InactivateClients` - Map change deactivation sequence
- `SV_Spawn_f` - Client spawn command after map change reconnect

#### Map Change Sequence
The extension mode now properly handles the map change sequence:
1. `SV_InactivateClients()` → Fire disconnect forwards, clear player state
2. `SV_ActivateServer()` → Fire `plugin_init`, `plugin_cfg`
3. `SV_Spawn_f()` → Reinitialize reconnecting clients, fire `client_connect`, `client_putinserver`

---

## [2.0.0] - 2025-12-04

### Added

#### ReHLDS Extension Mode (Metamod-Free Operation)
- **Standalone ReHLDS extension support** - KTP AMX can now run as a direct ReHLDS extension without requiring Metamod
- **Dual-mode operation** - Automatically detects and adapts to both Metamod and extension modes
- **ReHLDS API integration** - Full integration with ReHLDS hooks and callbacks
- **Game DLL function wrappers** (`KTPAMX_*` macros) - Unified API that works in both operating modes
- **Module frame callbacks** - `MNF_RegModuleFrameFunc()` / `MNF_UnregModuleFrameFunc()` for modules requiring per-frame processing (replaces Metamod's pfnStartFrame for modules)

#### New Forward: `client_cvar_changed`
- **Real-time cvar monitoring** - Instant notification when clients respond to ANY cvar query
- **Event-driven architecture** - Zero polling overhead, 100% callback-based
- **KTP-ReHLDS integration** - Receives `pfnClientCvarChanged` callbacks from modified engine
- **Simple plugin API** - Single forward handler receives all cvar responses

#### Build System Improvements
- **Windows build support** - `build_windows.bat` for native Windows builds
- **Linux build support** - `build_linux.sh` with WSL compatibility
- **Cross-platform packaging** - `collect_builds.bat` to gather builds from both platforms
- **WSL build integration** - `build_linux_wsl.ps1` and `setup_wsl_build.ps1` for building Linux binaries from Windows
- **Plugin compilation toggle** - `--disable-plugins` configure flag to skip plugin compilation

#### Binary Renaming (KTP Branding)
- Main binary renamed from `amxmodx_mm` to `ktpamx` (Windows: `ktpamx.dll`, Linux: `ktpamx_i386.so`)
- Module binaries renamed from `*_amxx` suffix to `*_ktp` suffix
- Updated all default paths from `addons/amxmodx/` to `addons/ktpamx/`

### Changed

#### Core Architecture
- **Hybrid initialization** - Supports both `Meta_Attach()` (Metamod) and `AMXX_RehldsExtensionInit()` (ReHLDS extension)
- **Game DLL interface abstraction** - `g_pGameEntityInterface` pointer works in both modes
- **Forward execution** - All standard forwards now work in extension mode
- **Server command handling** - `amx` prefix commands work without Metamod

#### Path Defaults Updated
- `amxx_configsdir` default: `addons/ktpamx/configs`
- `amxx_pluginsdir` default: `addons/ktpamx/plugins`
- `amxx_datadir` default: `addons/ktpamx/data`

#### Build System
- `AMBuildScript` - Updated for KTP binary naming and optional plugin compilation
- `PackageScript` - Reorganized packaging for KTP AMX distribution
- `configure.py` - Added `--disable-plugins` option

#### Code Quality
- Added extensive debug logging throughout core systems (controlled by `AMXXLOG_Log`)
- Improved CRLF handling in config file parsing (CVault.cpp)
- Fixed cvar registration to properly handle pre-existing config values
- Added null pointer checks throughout player handling code

### Fixed

- **CVault CRLF handling** - Fixed "Can't use values with ASCII control characters" errors when config files have Windows line endings
- **Cvar registration race condition** - Properly handle cvars set by configs before plugin registration
- **Extension mode game DLL access** - Properly resolve server library base address in non-Metamod mode
- **Module loading in extension mode** - Graceful handling of Metamod-dependent modules

### Technical Details

#### New Global Variables
- `g_bRunningWithMetamod` - Boolean flag indicating Metamod presence
- `g_bRehldsExtensionInit` - Boolean flag indicating ReHLDS extension initialization
- `g_pGameEntityInterface` - Pointer to game DLL functions (works in both modes)

#### New Exported Functions (Extension Mode)
- `AMXX_RehldsExtensionInit()` - Entry point for ReHLDS extension loading
- `AMXX_RehldsExtensionShutdown()` - Cleanup for extension unloading

#### Hook Registrations (Extension Mode)
- `SV_DropClient` - Client disconnect handling
- `SV_ActivateServer` - Server activation (map load)
- `Cvar_DirectSet` - Cvar change monitoring
- `SV_WriteFullClientUpdate` - Client info updates
- `ED_Alloc` / `ED_Free` - Entity allocation tracking
- `SV_StartSound` - Sound emission hook
- `PF_Remove_I` - Entity removal hook
- `ClientConnected` / `SV_ConnectClient` - Client connection handling

### Compatibility Notes

- **Requires KTP-ReHLDS** for `client_cvar_changed` forward functionality
- **Backwards compatible** - All existing AMX Mod X plugins work unchanged
- **Standard ReHLDS compatible** - Extension mode works with standard ReHLDS (without `client_cvar_changed`)
- **Metamod compatible** - Can still run as traditional Metamod plugin

## [1.10.0] - Upstream

Base version forked from AMX Mod X 1.10.0.5468-dev.

See [AMX Mod X releases](https://github.com/alliedmodders/amxmodx/releases) for upstream changelog.

---

## Version History Summary

| Version | Date | Description |
|---------|------|-------------|
| 2.6.13 | 2026-03-04 | CTaskMngr use-after-free on changelevel during task callback, new menu handler use-after-free |
| 2.6.12 | 2026-03-03 | Forward execute invalid pointer crash prevention, SP forward free list reuse bug fix |
| 2.6.11 | 2026-02-25 | SP forward dedup crash fix, pvPrivateData null checks, CRank infinite loop fix, cvar null guard |
| 2.6.10 | 2026-02-17 | Extension mode subsystem dedup: flat plugin_init time across map changes |
| 2.6.9 | 2026-02-01 | DODX runtime pdata offset detection for Ubuntu 22.04/24.04 |
| 2.6.8 | 2026-01-31 | Extension mode header stubs, Docker build support |
| 2.6.7 | 2026-01-24 | DODX dod_damage_pre forward, dodx_give_grenade + player manipulation natives, grenade fix |
| 2.6.6 | 2026-01-23 | DODX dodx_send_ammox native for HUD ammo sync |
| 2.6.5 | 2026-01-23 | DODX dodx_set_user_noclip native |
| 2.6.4 | 2026-01-22 | DODX grenade ammo natives, consistency hook fix, precache timing fix |
| 2.6.3 | 2026-01-06 | ktp_discord.inc v1.2.0: Draft channel support |
| 2.6.2 | 2025-12-31 | DODX score broadcasting natives, ktp_discord.inc cleanup |
| 2.6.1 | 2025-12-26 | ktp_discord.inc v1.1.0 (curl module), RH_SV_Rcon hook constant |
| 2.6.0 | 2025-12-21 | ktp_drop_client native, ktp_discord.inc shared include |
| 2.5.1 | 2025-12-20 | DODX dodx_set_pl_teamname native for player team names |
| 2.5.0 | 2025-12-19 | HLStatsX integration: match ID, stats flush/reset natives |
| 2.4.0 | 2025-12-16 | DODX shot tracking, module SDK extensions, log file fix, debug cleanup |
| 2.3.0 | 2025-12-14 | DODX extension mode complete, TraceLine hook, stats_logging crash fix |
| 2.2.0 | 2025-12-08 | register_event/register_logevent extension mode, module API |
| 2.1.0 | 2025-12-06 | Map change support, client commands, menu systems in extension mode |
| 2.0.0 | 2025-12-04 | Major release: ReHLDS extension mode, KTP branding, client_cvar_changed |
| 1.10.0 | - | Base fork from AMX Mod X |

[2.6.13]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.13
[2.6.12]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.12
[2.6.11]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.11
[2.6.10]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.10
[2.6.9]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.9
[2.6.8]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.8
[2.6.7]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.7
[2.6.6]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.6
[2.6.5]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.5
[2.6.4]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.4
[2.6.3]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.3
[2.6.2]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.2
[2.6.1]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.1
[2.6.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.6.0
[2.5.1]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.5.1
[2.5.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.5.0
[2.4.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.4.0
[2.3.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.3.0
[2.2.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.2.0
[2.1.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.1.0
[2.0.0]: https://github.com/afraznein/KTPAMXX/releases/tag/v2.0.0
[1.10.0]: https://github.com/alliedmodders/amxmodx/releases/tag/1.10.0
