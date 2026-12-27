#!/usr/bin/env python3
"""Behaviour tests for the capture buffers in ktp_stats_capture.inc.

A line without a producer sequence must never take a slot a tracked row needs. This script
rewrites the shipped buffer, flush and client_command code as C++ (the same converter as
test_own_weapon_ledger.py), runs it at far more traffic than a match has and reads the log.

  test_capture_buffers.py              run the scenarios
  test_capture_buffers.py --selftest   break the buffers in known ways; each must fail
  test_capture_buffers.py --source F   run them against another copy of the .inc
"""

from pathlib import Path
import argparse
import re
import subprocess
import sys
import tempfile

from test_own_weapon_ledger import CAPTURE, to_cpp

FUNCTIONS = [
    "ksc_next_buffer_order", "ksc_buffer", "ksc_untracked_buffer", "ksc_life_buffer", "ksc_flush",
    "ksc_is_seeded_chatter", "ksc_log_player_action", "client_command",
]


def function(source: str, name: str) -> str:
    m = re.search(rf"^(?:stock|public) (?:bool:)?{name}\([^\n]*\) \{{\n.*?^\}}\n", source, re.M | re.S)
    assert m, f"{name} not found"
    return m[0]


def block(source: str) -> str:
    code = "".join(function(source, n) for n in FUNCTIONS)
    defines = re.findall(r"^#define KSC_(?:LIFE_|UNTRACKED_|CHATTER_|BUF_|VOICE_|EVENT_)\w+ .*$", source, re.M)
    defines = [re.sub(r"\s*//.*", "", d) for d in defines]
    events = re.search(r"^enum \{\n\tKSC_EVENT_LIFE.*?^\}", source, re.M | re.S)
    assert events, "the event type enum was not found"
    tables = re.findall(r"^new const (?:g_kscVoiceMenuSlots|g_kscSignalNames)\[.*?^\}\n", source, re.M | re.S)
    tables = [re.sub(r"^new const (\w+(?:\[\d+\])+)\[\]", r"static const char *\1", t).rstrip() + ";\n" for t in tables]
    used = set(re.findall(r"\bg_ksc\w+", code)) - {"g_kscVoiceMenuSlots", "g_kscSignalNames"}
    plain = []
    for name in sorted(used):
        m = re.search(rf"^new ((?:Float:|bool:)?{name}\b[^\n]*)$", source, re.M)
        assert m, f"no declaration for {name}"
        plain.append(f"new {re.sub(r'//.*', '', m[1]).strip()}")
    # Pawn passes an array element as an address, and sizes an inner dimension as x[].
    code = re.sub(r"\b(equal|str_to_num)\((\w+)\[", r"\1(&\2[", code)
    code = code.replace("sizeof(g_kscVoiceMenuSlots[])", "sizeof(g_kscVoiceMenuSlots[0])")
    code = code.replace('^"', '\\"')
    cpp = to_cpp("\n".join(plain) + "\n" + code)
    return "\n".join(defines) + "\n" + events[0] + ";\n" + "".join(tables) + cpp


FAKE = r"""
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
using std::min;
#define MAX_PLAYERS 32
#define PAWN_SIZEOF(x) ((int)(sizeof(x) / sizeof((x)[0])))
#define charsmax(x) (PAWN_SIZEOF(x) - 1)
#define PLUGIN_CONTINUE 0
static const int cellmax = INT_MAX;
static float now_ = 1;
static std::string argv_[2];
static std::vector<std::string> wire;

static std::string str(const int *s) { std::string r; while (*s) r += (char)*s++; return r; }
static std::string str(const char *s) { return s; }
static void put(int *out, int len, const std::string &in) {
  int n = min(len, (int)in.size()); for (int i = 0; i < n; i++) out[i] = in[i]; out[n] = 0; }
static void copy(int *out, int len, const int *in) { put(out, len, str(in)); }
static int strlen(const int *s) { return (int)str(s).size(); }
static int str_to_num(const int *s) { return atoi(str(s).c_str()); }
template <typename A, typename B> bool equal(const A *a, const B *b, int n = 0) {
  return n ? str(a).compare(0, n, str(b), 0, n) == 0 : str(a) == str(b); }
static void fill(std::string &f, const std::string &v) { f.replace(f.find("%s"), 2, v); }
template <typename... A> void formatex(int *out, int len, const char *fmt, const A *...a) {
  std::string f(fmt); (fill(f, str(a)), ...); put(out, len, f); }
template <typename T> void arrayset(T *a, int v, int n) { for (int i = 0; i < n; i++) a[i] = v; }
template <typename... A> void log_amx(const char *, A...) {}
static void read_argv(int i, int *out, int len) { put(out, len, argv_[i]); }
static float get_gametime() { return now_; }
static bool ksc_enabled() { return true; }
static bool is_user_connected(int) { return true; }
static bool player_menu_info(int, int &, int &) { return false; }
static void ksc_wire_sanitize(const int *in, int *out, int len) { copy(out, len, in); }
static void ksc_player_str(int id, int *out, int len) { put(out, len, "p" + std::to_string(id)); }
static void ksc_log_retain(const int *line, int) { wire.push_back(str(line)); }
"""

WORLD = r"""
#define CHECK(cond) do { if (!(cond)) { printf("  FAIL %s:%d %s\n", __func__, __LINE__, #cond); fails++; } } while (0)
static int fails = 0;
static void fresh() { ksc_flush(); wire.clear(); now_ = 1; }
static void cells(const std::string &s, int (&out)[1024]) { put(out, 1023, s); }
static bool tracked(const std::string &s) { int c[1024]; cells(s, c); return ksc_buffer(c, KSC_EVENT_DAMAGE); }
static bool untracked(const std::string &s) { int c[1024]; cells(s, c); return ksc_untracked_buffer(c); }
static bool life(const std::string &s) { int c[1024]; cells(s, c); return ksc_life_buffer(c); }
static void say(int id, const char *cmd, const char *arg = "") { argv_[0] = cmd; argv_[1] = arg; client_command(id); }
static int count(const std::string &part) {
  int n = 0; for (auto &l : wire) n += l.find(part) != std::string::npos; return n; }

// One minute of play: `busy` slots send `rate` commands a second, and 100 tracked rows
// fall in every flush window, spread through it.
static int play(int busy, int rate, bool menus) {
  fresh(); int sent = 0;
  for (int window = 0; window < 12; window++) {
    for (int step = 0; step < 500; step++) {
      now_ += 0.01f;
      for (int id = 1; id <= busy; id++)
        for (int k = 0; k < rate; k += 100)
          if (menus) { say(id, "voice_menu2"); say(id, "menuselect", "2"); }
          else say(id, k % 200 ? "signal_yes" : "voice_negative");
      if (step % 5 == 0) { tracked("row"); sent++; }
    }
    ksc_flush();
  }
  return sent - count("row"); }

static void one_busy_player_costs_no_tracked_row() { CHECK(play(1, 800, false) == 0); }
static void a_full_server_of_them_costs_no_tracked_row() { CHECK(play(MAX_PLAYERS, 800, false) == 0); }
static void menu_picks_cost_no_tracked_row() { CHECK(play(MAX_PLAYERS, 400, true) == 0); }
static void untracked_lines_cost_no_tracked_row() {
  fresh(); for (int i = 0; i < 2000; i++) untracked("extra");
  bool all = true; for (int i = 0; i < KSC_BUF_MAX_ENTRIES; i++) all = tracked("row") && all;
  ksc_flush(); CHECK(all); CHECK(count("row") == KSC_BUF_MAX_ENTRIES); }
static void chatter_costs_no_untracked_line() {
  fresh(); for (int i = 0; i < 2000; i++) say(1 + i % MAX_PLAYERS, "voice_attack");
  CHECK(untracked("own_weapon_kill")); ksc_flush(); CHECK(count("own_weapon_kill") == 1); }
// The most dod.so plays: one voice command and one hand signal a second, each.
static void everything_the_game_plays_is_recorded() {
  fresh();
  for (int second = 0; second < 60; second++) {
    for (int id = 2; id <= MAX_PLAYERS; id++) { say(id, "voice_negative"); say(id, "signal_yes"); }
    for (int i = 0; i < 800; i++) say(1, "voice_attack");
    now_ += 1; if (second % 5 == 4) ksc_flush();
  }
  for (int id = 2; id <= MAX_PLAYERS; id++) {
    std::string who = "\"p" + std::to_string(id) + "\"";
    CHECK(count(who + " triggered \"voice_negative\"") == 60); CHECK(count(who + " triggered \"signal_yes\"") == 60); }
  CHECK(count("\"p1\" triggered \"voice_attack\"") > 0); }
static void a_menu_pick_keeps_its_name() {
  fresh(); say(3, "voice_menu2"); say(3, "menuselect", "2"); ksc_flush();
  CHECK(wire.size() == 1 && wire[0].find("\"p3\" triggered \"voicemenu_negative\"") == 0); }
static void a_bind_nobody_seeded_is_not_logged() {
  fresh(); say(3, "voice_bazooka"); say(3, "signal_wilco"); ksc_flush(); CHECK(wire.empty()); }
static void the_log_keeps_the_order_things_happened_in() {
  fresh(); say(1, "voice_attack"); tracked("a"); untracked("b"); life("c"); say(1, "signal_yes"); tracked("d");
  untracked("e"); ksc_flush();
  CHECK(wire.size() == 7);
  CHECK(wire.size() == 7 && wire[1] == "a" && wire[2] == "b" && wire[3] == "c" && wire[5] == "d" && wire[6] == "e"); }
static void a_full_tracked_ring_still_counts_its_drops() {
  fresh(); int before = g_kscDroppedByType[KSC_EVENT_DAMAGE];
  for (int i = 0; i < KSC_BUF_MAX_ENTRIES + 3; i++) tracked("row");
  CHECK(g_kscDroppedByType[KSC_EVENT_DAMAGE] - before == 3); }

int main() {
  one_busy_player_costs_no_tracked_row(); a_full_server_of_them_costs_no_tracked_row();
  menu_picks_cost_no_tracked_row(); untracked_lines_cost_no_tracked_row(); chatter_costs_no_untracked_line();
  everything_the_game_plays_is_recorded(); a_menu_pick_keeps_its_name(); a_bind_nobody_seeded_is_not_logged();
  the_log_keeps_the_order_things_happened_in(); a_full_tracked_ring_still_counts_its_drops();
  printf(fails ? "BUFFERS_FAIL\n" : "BUFFERS_OK\n");
  return fails ? 1 : 0;
}
"""

# (what is broken, text to find, replacement, the scenario that must catch it)
MUTATIONS = [
    ("untracked lines use the tracked ring", "	copy(g_kscUntrackedBuffer[g_kscUntrackedCount], KSC_BUF_LINE_LEN - 1, line)\n",
     "	return ksc_buffer(line, KSC_EVENT_DAMAGE)\n", "untracked_lines_cost_no_tracked_row"),
    ("no per-player share", "if (g_kscChatterUsed[id] >= KSC_CHATTER_PER_PLAYER) {", "if (g_kscChatterCount >= KSC_CHATTER_BUF_MAX_ENTRIES) {",
     "everything_the_game_plays_is_recorded"),
    ("a share smaller than the game plays", "#define KSC_CHATTER_PER_PLAYER 12", "#define KSC_CHATTER_PER_PLAYER 8",
     "everything_the_game_plays_is_recorded"),
    ("the share is never handed back", "	arrayset(g_kscChatterUsed, 0, sizeof(g_kscChatterUsed))\n", "",
     "everything_the_game_plays_is_recorded"),
    ("pools are drained one after another", "min(min(data_at, life_at), min(untracked_at, chatter_at))",
     "data_at != cellmax ? data_at : min(life_at, min(untracked_at, chatter_at))",
     "the_log_keeps_the_order_things_happened_in"),
]


def run(source: str) -> str:
    with tempfile.TemporaryDirectory() as tmp:
        cpp, exe = Path(tmp) / "buffers.cpp", Path(tmp) / "buffers"
        cpp.write_text(FAKE + block(source) + WORLD, encoding="utf-8")
        built = subprocess.run(["g++", "-std=c++17", "-w", "-fsanitize=address,undefined", "-o", str(exe), str(cpp)],
                               capture_output=True, text=True)
        assert built.returncode == 0, f"the buffers did not compile as C++:\n{built.stderr[:4000]}"
        ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        return ran.stdout + ran.stderr[:2000]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--source", type=Path, default=CAPTURE)
    args = ap.parse_args()
    source = args.source.read_text(encoding="utf-8")

    if not args.selftest:
        out = run(source)
        print(out, end="")
        return 0 if out.endswith("BUFFERS_OK\n") else 1

    bad = 0
    for what, old, new, scenario in MUTATIONS:
        assert source.count(old) == 1, f"mutation no longer matches the source: {what}"
        caught = f"FAIL {scenario}:" in run(source.replace(old, new))
        print(f"{'caught' if caught else 'MISSED'}: {what}")
        bad += not caught
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
