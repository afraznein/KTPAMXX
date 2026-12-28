// vim: set ts=4 sw=4 tw=99 noet:
#ifndef _INCLUDE_KTP_CMD_ACCESS_H
#define _INCLUDE_KTP_CMD_ACCESS_H

// Whether core may hand a client's command to the plugin that registered it.
// Free of engine types so scripts/test_cmd_access.cpp can run it.

#ifdef _WIN32
#include <string.h>
#define KTP_STRICMP _stricmp
#else
#include <strings.h>
#define KTP_STRICMP strcasecmp
#endif

// ADMIN_ADMIN and ADMIN_USER in plugins/include/amxconst.inc.
static const int KTP_ADMIN_ADMIN = 1 << 24;
static const int KTP_ADMIN_USER = 1 << 25;

// Same answer as cmd_access() in amxmisc.inc. If the two disagree, core refuses
// someone the plugin would have let in.
inline bool KTPCommandAllowed(int level, int userFlags, bool isServerHost)
{
	if (level == 0 || isServerHost)
		return true;
	if (level == KTP_ADMIN_ADMIN)
		return userFlags > 0 && !(userFlags & KTP_ADMIN_USER);
	return (userFlags & level) != 0;
}

// A plugin that registers bare "say" is listening to chat, not offering a command,
// so its flag must not cost ordinary players their chat. "say .foo" is a command.
inline bool KTPIsChatListener(const char *command, const char *argument)
{
	return !*argument && (!KTP_STRICMP(command, "say") || !KTP_STRICMP(command, "say_team"));
}

// Per-player budget for refusal log lines, so a bound key cannot flood the log.
struct KTPRefusalLog
{
	static const int BURST = 5;
	static const long REFILL_SECS = 10;

	int budget;
	int skipped;
	long refilled;

	KTPRefusalLog() { Reset(); }

	void Reset()
	{
		budget = BURST;
		skipped = 0;
		refilled = 0;
	}

	// now is wall-clock seconds: server time stands still while the game is paused.
	// True when this refusal gets a line; unlogged is how many before it did not.
	bool Take(long now, int &unlogged)
	{
		const long earned = (now - refilled) / REFILL_SECS;
		if (now < refilled || earned >= BURST)
		{
			budget = BURST;
			refilled = now;
		}
		else if (earned > 0)
		{
			budget = budget + earned < BURST ? budget + static_cast<int>(earned) : BURST;
			refilled += earned * REFILL_SECS;
		}

		if (budget == 0)
		{
			skipped++;
			return false;
		}

		budget--;
		unlogged = skipped;
		skipped = 0;
		return true;
	}
};

#endif // _INCLUDE_KTP_CMD_ACCESS_H
