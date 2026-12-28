// Exercises amxmodx/KTPCmdAccess.h -- core's own check of a command's admin flag.
// Built and run by ci.yml twice: once with -DNEGATIVE_CONTROL, which must FAIL, and
// once without, which must pass.
//
// The negative control is the dispatch loop before the check: every match runs.
//
// Dispatch() mirrors the loop in SV_ClientCommand_RH, amxmodx/meta_api.cpp;
// scripts/test_cmd_access_order.py holds the real one to the same shape.
#include <stdio.h>
#include <string>
#include <vector>
#include "KTPCmdAccess.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

enum { ALL = 0, KICK = 1 << 2, CHAT = 1 << 8, RCON = 1 << 11, ANY_ADMIN = 1 << 24, USER = 1 << 25 };
enum { CONTINUE = 0, HANDLED = 1 };

struct Registration { std::string command, argument; int flags; int returns; int calls; };

struct Result { bool reachedGame; int refused; };

static Result Dispatch(std::vector<Registration> &list, const char *cmd, const char *arg, int userFlags, bool isServerHost = false)
{
	Result result = { true, 0 };
	for (auto &r : list)
	{
		if (KTP_STRICMP(r.command.c_str(), cmd) || (!r.argument.empty() && KTP_STRICMP(r.argument.c_str(), arg)))
			continue;
#ifndef NEGATIVE_CONTROL
		if (!KTPCommandAllowed(r.flags, userFlags, isServerHost) && !KTPIsChatListener(r.command.c_str(), r.argument.c_str()))
		{
			result.refused++;
			continue;
		}
#endif
		r.calls++;
		if (r.returns & HANDLED)
		{
			result.reachedGame = false;
			return result;
		}
	}
	if (result.refused)
		result.reachedGame = false;
	return result;
}

static void TestLevels()
{
	CHECK(KTPCommandAllowed(ALL, 0, false), "flag 0 is open to a player with no flags");
	CHECK(KTPCommandAllowed(ALL, USER, false), "flag 0 is open to an ordinary player");
	CHECK(!KTPCommandAllowed(RCON, USER, false), "an ordinary player lacks rcon");
	CHECK(!KTPCommandAllowed(RCON, KICK, false), "an admin without the flag is refused");
	CHECK(KTPCommandAllowed(RCON, KICK | RCON, false), "an admin with the flag is allowed");
	CHECK(KTPCommandAllowed(KICK | RCON, KICK, false), "any one of several flags is enough");
	CHECK(KTPCommandAllowed(ANY_ADMIN, KICK, false), "ADMIN_ADMIN takes any admin flag");
	CHECK(!KTPCommandAllowed(ANY_ADMIN, USER, false), "ADMIN_ADMIN refuses an ordinary player");
	CHECK(!KTPCommandAllowed(ANY_ADMIN, 0, false), "ADMIN_ADMIN refuses a player with no flags");
	CHECK(KTPCommandAllowed(USER, USER, false), "ADMIN_USER takes an ordinary player");
	CHECK(KTPCommandAllowed(RCON, 0, true), "a listen server's host is allowed");
}

static void TestDispatch()
{
	std::vector<Registration> list = { { "x_admin", "", RCON, HANDLED, 0 }, { "x_open", "", ALL, HANDLED, 0 } };
	Result r = Dispatch(list, "x_admin", "", USER);
	CHECK(list[0].calls == 0 && r.refused == 1 && !r.reachedGame, "an ordinary player never reaches an admin handler");
	r = Dispatch(list, "x_admin", "", RCON);
	CHECK(list[0].calls == 1 && r.refused == 0, "an admin reaches it");
	r = Dispatch(list, "x_open", "", 0);
	CHECK(list[1].calls == 1 && r.refused == 0, "an open command still runs for everyone");
	r = Dispatch(list, "kill", "", USER);
	CHECK(r.refused == 0 && r.reachedGame, "a command no plugin registered goes to the game");

	// Two plugins on one command: refusing the first must not cost the second its call.
	list = { { "x_both", "", RCON, HANDLED, 0 }, { "x_both", "", ALL, HANDLED, 0 } };
	Dispatch(list, "x_both", "", USER);
	CHECK(list[0].calls == 0 && list[1].calls == 1, "an open registration of the same command still runs");
}

static void TestChat()
{
	// Bare "say" with a flag is how a chat plugin listens to every line.
	std::vector<Registration> list = { { "say", "", CHAT, CONTINUE, 0 }, { "say", ".foo", RCON, HANDLED, 0 }, { "say", ".ready", ALL, CONTINUE, 0 } };
	Result r = Dispatch(list, "say", "hello", USER);
	CHECK(list[0].calls == 1 && r.refused == 0 && r.reachedGame, "ordinary chat is not refused");
	r = Dispatch(list, "SAY", ".ready", USER);
	CHECK(list[2].calls == 1 && r.refused == 0 && r.reachedGame, "an open chat command still runs");
	r = Dispatch(list, "say", ".foo", USER);
	CHECK(list[1].calls == 0 && r.refused == 1 && !r.reachedGame, "a refused chat command does not run or come out as chat");
	CHECK(KTPIsChatListener("say_team", "") && !KTPIsChatListener("say", ".foo") && !KTPIsChatListener("x_admin", ""),
		"only bare say and say_team are listeners");
}

static void TestLogBudget()
{
	KTPRefusalLog log;
	int unlogged = -1, lines = 0;
	const long t = 1700000000;
	for (int i = 0; i < 1000; i++)
		lines += log.Take(t, unlogged) ? 1 : 0;
	CHECK(lines == KTPRefusalLog::BURST, "a burst is capped");
	CHECK(log.Take(t + KTPRefusalLog::REFILL_SECS, unlogged) && unlogged == 1000 - KTPRefusalLog::BURST,
		"the next line says how many were not logged");
	CHECK(!log.Take(t + KTPRefusalLog::REFILL_SECS, unlogged), "one interval earns one line");
	CHECK(log.Take(t - 3600, unlogged), "a clock stepped back does not silence the log");

	log.Reset();
	lines = 0;
	for (long s = 0; s < 600; s++)
		for (int i = 0; i < 50; i++)
			lines += log.Take(t + s, unlogged) ? 1 : 0;
	CHECK(lines <= KTPRefusalLog::BURST + 600 / KTPRefusalLog::REFILL_SECS, "a held key stays within the budget");
	CHECK(lines >= 600 / KTPRefusalLog::REFILL_SECS, "and is still logged");
}

int main()
{
	TestLevels();
	TestDispatch();
	TestChat();
	TestLogBudget();
	printf("%s: %d failure(s)\n", fails ? "FAILED" : "OK", fails);
	return fails ? 1 : 0;
}
