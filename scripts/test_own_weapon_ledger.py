#!/usr/bin/env python3
"""Behaviour tests for the own-weapon ledger in ktp_stats_capture.inc.

This script rewrites that one block of Pawn as C++, compiles it against a small fake of the
game's weapon entities and runs it. What executes is the shipped source, not a copy of its rules.

The fake follows dod.so: a drop packs the weapon_* entity into a weaponbox (pev->owner becomes
the box), a pickup attaches the same entity to the new holder, and a freed edict keeps its owner,
gets nextthink -1 and may be handed out again later.

  test_own_weapon_ledger.py              run the scenarios
  test_own_weapon_ledger.py --selftest   break the ledger in known ways; each must fail
  test_own_weapon_ledger.py --source F   run them against another copy of the .inc
"""

from pathlib import Path
import argparse
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAPTURE = ROOT / "plugins" / "dod" / "ktp_stats_capture.inc"
TYPES = {"": "int", "bool": "bool", "Float": "float"}


def split_commas(text: str) -> list[str]:
    parts, depth, cur = [], 0, ""
    for ch in text:
        depth += ch in "([{"
        depth -= ch in ")]}"
        if ch == "," and depth == 0:
            parts.append(cur.strip())
            cur = ""
        else:
            cur += ch
    return parts + [cur.strip()] if cur.strip() else parts


def declare(item: str) -> str:
    tag, _, rest = item.rpartition(":") if re.match(r"(bool|Float):", item) else ("", "", item)
    return f"{TYPES[tag]} {rest}"


def ledger_block(source: str) -> str:
    start = re.search(r"^// Own-weapon kills", source, re.M)
    end = source.find("stock ksc_emit_own_weapon_kill(")
    assert start and end > start.start(), "own-weapon ledger block not found"
    return source[start.start():end]


def to_cpp(pawn: str) -> str:
    """The Pawn subset the ledger uses, as C++. Anything it cannot read fails the compile."""
    pawn = re.sub(r"//[^\n]*", "", pawn)
    pawn = re.sub(r"\bsizeof\(", "PAWN_SIZEOF(", pawn)
    pawn = re.sub(r"\bcase ([^:]+):", lambda m: " ".join(f"case {c}:" for c in split_commas(m[1])), pawn)

    protos = []

    def function(m: re.Match) -> str:
        tag, name, params, body = m[1] or "", m[2], m[3], m[4]
        args = ", ".join(declare(re.sub(r"^const ", "", p)) for p in split_commas(params))
        kind = TYPES[tag] if tag or re.search(r"\breturn [^\n]", body) else "void"
        protos.append(f"{kind} {name}({args});")
        return f"{kind} {name}({args}) {{{body}\n}}"

    pawn = re.sub(r"^(?:stock|public) (?:(bool|Float):)?(\w+)\(([^\n]*)\) \{(.*?)\n\}",
                  function, pawn, flags=re.M | re.S)
    out, open_parens = [], 0
    for line in pawn.splitlines():
        m = re.match(r"(\s*)(for \()?new (.*)$", line)
        if not m:
            pass
        elif m[2]:
            line = f"{m[1]}for (int {m[3]}"
        else:
            line = m[1] + " ".join(declare(d) + ";" for d in split_commas(m[3]))
        # Pawn ends a statement at the newline; C++ needs it said.
        bare = line.rstrip()
        inside = open_parens > 0
        open_parens += 0 if bare.lstrip().startswith("#") else bare.count("(") - bare.count(")")
        if bare and not inside and open_parens == 0 and not bare.lstrip().startswith("#") and re.search(r"(\)|\]|\w|\+\+|--)$", bare) \
                and not re.match(r"\s*(if|for|else|while|switch)\b", bare):
            line = bare + ";"
        out.append(line)
    body = "\n".join(out)
    first = min(i for i in (body.find("\nint ksc_"), body.find("\nvoid ksc_"), body.find("\nbool ksc_"))
                if i >= 0)
    return body[:first] + "\n" + "\n".join(protos) + body[first:]


FAKE = r"""
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#define MAX_PLAYERS 32
#define DODMAX_WEAPONS 46
#define PAWN_SIZEOF(x) ((int)(sizeof(x) / sizeof((x)[0])))
#define charsmax(x) (PAWN_SIZEOF(x) - 1)
enum { DODW_GARAND = 5, DODW_SCOPED_KAR, DODW_THOMPSON, DODW_STG44, DODW_SPRINGFIELD, DODW_KAR, DODW_BAR,
  DODW_MP40, DODW_MG42 = 17, DODW_30_CAL, DODW_M1_CARBINE = 20, DODW_MG34, DODW_GREASEGUN, DODW_FG42, DODW_K43,
  DODW_ENFIELD, DODW_STEN, DODW_BREN, DODW_BAZOOKA = 29, DODW_PANZERSCHRECK, DODW_PIAT,
  DODW_KAR_BAYONET = 34, DODW_GARAND_BUTT = 38, DODW_ENFIELD_BAYONET, DODW_K43_BUTT = 41 };
enum { RH_ED_Free = 1, INVALID_HOOKCHAIN = 0, HC_CONTINUE = 0 };
struct Owner {} var_owner; struct Next {} var_nextthink; struct Class {} var_classname;

struct Ent { bool used = false; std::string cls; int owner = -1; float next = 0; };
struct Man { bool on = false, alive = false; int userid = 0; float at[3] = {0, 0, 0}; };
static Ent ents[1000];
static Man men[MAX_PLAYERS + 1];
static float now_ = 1;
static bool hook_ok = true, hooked = false, capture_on = true;
struct Line { int killer, victim, wpn; };
static std::vector<Line> lines;

static const char *logname(int w) { switch (w) { case 5: return "garand"; case 7: return "thompson";
  case 10: return "kar"; case 11: return "bar"; case 38: return "garandbutt"; } return "other"; }
static int get_maxplayers() { return MAX_PLAYERS; }
static float get_gametime() { return now_; }
static bool ksc_enabled() { return capture_on; }
static bool is_user_connected(int id) { return men[id].on; }
static bool is_user_alive(int id) { return men[id].alive; }
static int get_user_userid(int id) { return men[id].userid; }
static void log_amx(const char *) {}
static int RegisterHookChain(int, const char *) { hooked = hook_ok; return hook_ok ? 1 : 0; }
template <typename T, typename V> void arrayset(T *a, V v, int n) { for (int i = 0; i < n; i++) a[i] = (T)v; }
static void put(int *out, const char *in) { while ((*out++ = *in++)) {} }
static std::string str(const int *s) { std::string r; while (*s) r += (char)*s++; return r; }
static void xmod_get_wpnlogname(int w, int *out, int) { put(out, logname(w)); }
static void formatex(int *out, int, const char *fmt, const int *arg) {
  std::string f(fmt); f.replace(f.find("%s"), 2, str(arg)); put(out, f.c_str()); }
static bool equal(const int *a, const int *b) { return str(a) == str(b); }
static int get_entvar(int e, Owner) { return ents[e].owner; }
static float get_entvar(int e, Next) { return ents[e].next; }
static void get_entvar(int e, Class, int *out, int) { put(out, ents[e].cls.c_str()); }
static int get_user_weapons(int id, int *, int &) {
  int bits = 0;
  for (int e = 33; e < 1000; e++) if (ents[e].used && ents[e].owner == id)
    for (int w = 1; w < 32; w++) if (ents[e].cls == std::string("weapon_") + logname(w)) bits |= 1 << w;
  return bits; }
// Read only by ledgers that go by position.
static bool dodx_get_user_origin(int id, float *o) { memcpy(o, men[id].at, 12); return true; }
static float get_distance_f(const float *a, const float *b) {
  return sqrtf((a[0]-b[0])*(a[0]-b[0]) + (a[1]-b[1])*(a[1]-b[1]) + (a[2]-b[2])*(a[2]-b[2])); }
template <typename... A> void ksc_emit_own_weapon_kill(int k, int v, int w, A...) { lines.push_back({k, v, w}); }
"""

WORLD = r"""
#define CHECK(cond) do { if (!(cond)) { printf("  FAIL %s:%d %s\n", __func__, __LINE__, #cond); fails++; } } while (0)
static int fails = 0, next_userid = 100;
enum { T = 1, A = 2, B = 3, C = 4 };
static bool paused = false;

static int make(const char *cls, int owner) {
  int e = 33; while (ents[e].used) e++;
  ents[e].used = true; ents[e].cls = cls; ents[e].owner = owner; ents[e].next = 0; return e; }
static void free_ent(int e) {
#ifdef FOLLOWS_ENTITIES
  if (hooked) ksc_gun_ent_freed(e);
#endif
  ents[e].used = false; ents[e].next = -1; }
static void tick(float s) { for (float end = now_ + s; now_ < end;) { now_ += 0.5f; ksc_gun_poll(); } }
static int spawn(int id, int w) {
  men[id].on = men[id].alive = true; if (!men[id].userid) men[id].userid = next_userid++;
  int e = make((std::string("weapon_") + logname(w)).c_str(), id);
  ksc_gun_reset_player(id); tick(0.5f); return e; }
static void at(int id, float x, float y, float z) { men[id].at[0] = x; men[id].at[1] = y; men[id].at[2] = z; }
static int box(int gun) { int id = ents[gun].owner, b = make("weaponbox", id); ents[gun].owner = b; return b; }
static int die(int id, int gun, int killer, int w) {
  ksc_gun_on_death(killer, id, w); men[id].alive = false; return ents[gun].owner == id ? box(gun) : 0; }
static int drop(int id, int gun, int w) { int b = box(gun); if (!paused) dod_client_weaponpickup(id, w, 0); return b; }
static void take(int id, int b, int gun, int w) {
  ents[gun].owner = id; free_ent(b); if (!paused) dod_client_weaponpickup(id, w, 1); }
static bool only(int k, int v) { return lines.size() == 1 && lines[0].killer == k && lines[0].victim == v; }
static void fresh() {
  for (Ent &e : ents) e = Ent(); for (Man &m : men) m = Man();
  lines.clear(); now_ = 1; hook_ok = capture_on = true; hooked = paused = false;
#ifdef FOLLOWS_ENTITIES
  ksc_gun_init();
#else
  ksc_gun_ground_clear(); for (int i = 1; i <= MAX_PLAYERS; i++) ksc_gun_reset_player(i);
#endif
}

// A Lane B run's positions: another thompson lay nearer to B than A's when B took A's.
static void two_guns(bool older_still_there, int &gun_t, int &box_t, int &gun_a, int &box_a) {
  fresh();
  gun_t = spawn(T, DODW_THOMPSON); at(T, 1054, -412, -500);
  box_t = die(T, gun_t, 0, 0);
  tick(30);
  if (!older_still_there) { free_ent(gun_t); free_ent(box_t); }
  gun_a = spawn(A, DODW_THOMPSON); int gun_b = spawn(B, DODW_GARAND);
  tick(30);
  at(A, 1038, -425, -500); box_a = die(A, gun_a, 0, 0);
  at(B, 1300, -100, -535); drop(B, gun_b, DODW_GARAND);
  at(B, 1053, -354, -535); }

static void older_gun_gone() {
  int gt, bt, ga, ba; two_guns(false, gt, bt, ga, ba);
  take(B, ba, ga, DODW_THOMPSON); ksc_gun_on_death(B, A, DODW_THOMPSON);
  CHECK(only(B, A)); }
static void older_gun_still_there() {
  int gt, bt, ga, ba; two_guns(true, gt, bt, ga, ba);
  take(B, ba, ga, DODW_THOMPSON); ksc_gun_on_death(B, A, DODW_THOMPSON);
  CHECK(only(B, A)); }
static void as_gun_is_never_credited_to_the_older_owner() {
  int gt, bt, ga, ba; two_guns(true, gt, bt, ga, ba);
  take(B, ba, ga, DODW_THOMPSON); ksc_gun_on_death(B, T, DODW_THOMPSON);
  CHECK(lines.empty()); }
static void the_older_gun_taken_on_purpose() {
  int gt, bt, ga, ba; two_guns(true, gt, bt, ga, ba);
  at(B, 1038, -425, -500);
  take(B, bt, gt, DODW_THOMPSON); ksc_gun_on_death(B, A, DODW_THOMPSON);
  CHECK(lines.empty());
  ksc_gun_on_death(B, T, DODW_THOMPSON); CHECK(only(B, T)); }
static void a_reused_index_does_not_keep_its_old_owner() {
  fresh(); int ga = spawn(A, DODW_THOMPSON), gb = spawn(B, DODW_GARAND);
  int ba = die(A, ga, 0, 0); free_ent(ga); free_ent(ba); tick(1);
  int map_gun = make("weapon_thompson", -1); CHECK(map_gun == ga);
  drop(B, gb, DODW_GARAND); int b = make("weaponbox", 0); ents[map_gun].owner = b;
  take(B, b, map_gun, DODW_THOMPSON); ksc_gun_on_death(B, A, DODW_THOMPSON);
  CHECK(lines.empty()); }
static void a_gun_nobody_was_seen_with_has_no_owner() {
  fresh(); int gb = spawn(B, DODW_GARAND), gc = spawn(C, DODW_GARAND);
  int m = make("weapon_bar", -1), b = make("weaponbox", 0); ents[m].owner = b;
  drop(B, gb, DODW_GARAND); take(B, b, m, DODW_BAR); tick(5);
  b = drop(B, m, DODW_BAR); drop(C, gc, DODW_GARAND); take(C, b, m, DODW_BAR);
  ksc_gun_on_death(C, B, DODW_BAR); CHECK(lines.empty()); }
static void two_hand_offs_keep_the_first_owner() {
  fresh(); int ga = spawn(A, DODW_KAR), gb = spawn(B, DODW_GARAND), gc = spawn(C, DODW_BAR);
  int b = drop(A, ga, DODW_KAR); drop(B, gb, DODW_GARAND); take(B, b, ga, DODW_KAR); tick(400);
  b = die(B, ga, 0, 0); drop(C, gc, DODW_BAR); take(C, b, ga, DODW_KAR);
  ksc_gun_on_death(C, B, DODW_KAR); CHECK(lines.empty());
  ksc_gun_on_death(C, A, DODW_KAR_BAYONET); CHECK(only(C, A)); }
static void picking_your_own_gun_back_up_makes_it_yours() {
  fresh(); int ga = spawn(A, DODW_KAR); spawn(B, DODW_GARAND);
  int b = drop(A, ga, DODW_KAR); take(A, b, ga, DODW_KAR); tick(1);
  ksc_gun_on_death(A, B, DODW_KAR); ksc_gun_on_death(B, A, DODW_GARAND); CHECK(lines.empty()); }
static void a_gun_thrown_far_or_left_long_still_counts() {
  fresh(); int ga = spawn(A, DODW_KAR), gb = spawn(B, DODW_GARAND);
  at(A, 0, 0, 0); int b = die(A, ga, 0, 0); tick(400); at(B, 900, 0, 0);
  drop(B, gb, DODW_GARAND); take(B, b, ga, DODW_KAR);
  ksc_gun_on_death(B, A, DODW_KAR); CHECK(only(B, A)); }
static void a_hand_off_inside_a_stats_pause_is_seen_by_the_poll() {
  fresh(); int ga = spawn(A, DODW_KAR), gb = spawn(B, DODW_GARAND);
  paused = true; int b = drop(A, ga, DODW_KAR); drop(B, gb, DODW_GARAND); tick(1);
  take(B, b, ga, DODW_KAR); tick(1); paused = false;
  ksc_gun_on_death(B, A, DODW_KAR); CHECK(only(B, A)); }
static void a_restart_hands_out_new_guns() {
  fresh(); int ga = spawn(A, DODW_KAR), gb = spawn(B, DODW_GARAND);
  int b = drop(A, ga, DODW_KAR); drop(B, gb, DODW_GARAND); take(B, b, ga, DODW_KAR); tick(1);
  int nb = spawn(B, DODW_KAR); free_ent(ga); tick(1);
  ksc_gun_on_death(B, A, DODW_KAR); CHECK(lines.empty());
  b = drop(B, nb, DODW_KAR); int gc = spawn(C, DODW_GARAND); drop(C, gc, DODW_GARAND); take(C, b, nb, DODW_KAR);
  ksc_gun_on_death(C, B, DODW_KAR); CHECK(only(C, B)); }
static void no_hook_no_stat() {
#ifdef FOLLOWS_ENTITIES
  fresh(); hook_ok = false; ksc_gun_init();
  int ga = spawn(A, DODW_KAR), gb = spawn(B, DODW_GARAND);
  int b = drop(A, ga, DODW_KAR); drop(B, gb, DODW_GARAND); take(B, b, ga, DODW_KAR);
  ksc_gun_on_death(B, A, DODW_KAR); CHECK(lines.empty());
#endif
}

int main() {
  older_gun_gone(); older_gun_still_there(); as_gun_is_never_credited_to_the_older_owner();
  the_older_gun_taken_on_purpose(); a_reused_index_does_not_keep_its_old_owner();
  a_gun_nobody_was_seen_with_has_no_owner(); two_hand_offs_keep_the_first_owner();
  picking_your_own_gun_back_up_makes_it_yours(); a_gun_thrown_far_or_left_long_still_counts();
  a_hand_off_inside_a_stats_pause_is_seen_by_the_poll(); a_restart_hands_out_new_guns(); no_hook_no_stat();
  printf(fails ? "LEDGER_FAIL\n" : "LEDGER_OK\n");
  return fails ? 1 : 0;
}
"""

# (what is broken, text to find, replacement, the scenario that must catch it)
MUTATIONS = [
    ("a freed entity keeps its stamp", "if (ent > 0 && ent < KSC_GUN_ENT_MAX) {", "if (false) {",
     "a_reused_index_does_not_keep_its_old_owner"),
    ("a picked-up unknown gun becomes the holder's", "(g_kscGunPicked[id] & (1 << wpn)) ? KSC_GUN_UNKNOWN : ", "",
     "a_gun_nobody_was_seen_with_has_no_owner"),
    ("the holder is always stamped as owner", "if (ent && g_kscGunFirst[ent] == KSC_GUN_NO_STAMP)", "if (ent)",
     "older_gun_gone"),
    ("a loss outside the forward is not seen", "\t\t\t\tksc_gun_lost(id, w, false)\n", "\t\t\t\tcontinue\n",
     "a_hand_off_inside_a_stats_pause_is_seen_by_the_poll"),
    ("a missing free hook is ignored", '= RegisterHookChain(RH_ED_Free, "ksc_gun_ent_freed") != INVALID_HOOKCHAIN',
     "= true", "no_hook_no_stat"),
]


def run(source: str) -> str:
    block = ledger_block(source)
    follows = "#define FOLLOWS_ENTITIES\n" if "ksc_gun_ent_freed" in block else ""
    with tempfile.TemporaryDirectory() as tmp:
        cpp, exe = Path(tmp) / "ledger.cpp", Path(tmp) / "ledger"
        cpp.write_text(follows + FAKE + to_cpp(block) + WORLD, encoding="utf-8")
        built = subprocess.run(["g++", "-std=c++17", "-w", "-o", str(exe), str(cpp)], capture_output=True, text=True)
        assert built.returncode == 0, f"the ledger did not compile as C++:\n{built.stderr[:4000]}"
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60).stdout


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--source", type=Path, default=CAPTURE)
    args = ap.parse_args()
    source = args.source.read_text(encoding="utf-8")

    if not args.selftest:
        out = run(source)
        print(out, end="")
        return 0 if out.endswith("LEDGER_OK\n") else 1

    bad = 0
    for what, old, new, scenario in MUTATIONS:
        assert source.count(old) == 1, f"mutation no longer matches the source: {what}"
        caught = f"FAIL {scenario}:" in run(source.replace(old, new))
        print(f"{'caught' if caught else 'MISSED'}: {what}")
        bad += not caught
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
