// Exercises CTaskMngr's deferred clear: a task callback that changes map runs the
// next map's plugin_precache/plugin_init before startFrame() unwinds, and the tasks
// they register must survive. Built and run by ci.yml: once with -DNEGATIVE_CONTROL,
// which must FAIL, once against the pre-fix startFrame(), which must FAIL, and once
// as shipped, which must pass.
//
// CTask.cpp is compiled directly against stubs for the three forward calls it makes,
// so the real slot reuse, active count and deferral run here without a server.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <amtl/am-vector.h>
#include <amtl/am-autoptr.h>

typedef int cell;
struct AMX { int unused; };
struct CPluginMngr
{
	struct CPlugin
	{
		AMX amx;
		AMX *getAMX() { return &amx; }
	};
};

typedef void (*TaskFn)(cell id);
static TaskFn g_funcs[16];

void unregisterSPForward(int) {}
cell prepareCellArray(cell *, unsigned int, bool = false) { return 0; }
cell executeForwards(int id, ...)
{
	va_list ap;
	va_start(ap, id);
	cell taskId = va_arg(ap, cell);
	va_end(ap);
	if (id >= 0 && id < 16 && g_funcs[id])
		g_funcs[id](taskId);
	return 0;
}

// Skip the real amxmodx.h; the declarations above are all CTask.cpp uses from it.
#define AMXMODX_H
#define private public
#ifndef CTASK_SRC
#define CTASK_SRC "../amxmodx/CTask.cpp"
#endif
#include CTASK_SRC
#undef private

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

static CTaskMngr *mgr;
static CPluginMngr::CPlugin plugin;
static float curTime, timeLimit, timeLeft;
static int fired[16];

enum { F_WATCHDOG = 1, F_OLD_MAP, F_PRECACHE, F_INIT, F_INIT2, F_PLAIN };

static size_t LiveSlots()
{
	size_t n = 0;
	for (size_t i = 0; i < mgr->m_Tasks.length(); i++)
		if (!mgr->m_Tasks[i]->isFree())
			n++;
	return n;
}

static void Count(cell id) { fired[id]++; }

static void Register(int func, cell id, float base)
{
	g_funcs[func] = Count;
	mgr->registerTask(&plugin, func, 0, id, base, 0, NULL, 0);
}

// The watchdog shape: server_cmd("map") + server_exec() inside the callback. The
// engine runs the teardown clear, then the next map's precache and init, all before
// this returns.
static void WatchdogChangesMap(cell id)
{
	fired[id]++;
	mgr->clear();
	Register(F_PRECACHE, F_PRECACHE, 0.5f);
	Register(F_INIT, F_INIT, 0.5f);
	Register(F_INIT2, F_INIT2, 0.5f);
}

static void Reset()
{
	delete mgr;
	mgr = new CTaskMngr;
	curTime = 10.0f;
	timeLimit = timeLeft = 0.0f;
	mgr->registerTimers(&curTime, &timeLimit, &timeLeft);
	memset(fired, 0, sizeof(fired));
	memset(g_funcs, 0, sizeof(g_funcs));
}

static void Advance(float dt)
{
	curTime += dt;
	mgr->startFrame();
}

int main()
{
	// ---------------- map change from inside a task callback ----------------
	Reset();
	g_funcs[F_WATCHDOG] = WatchdogChangesMap;
	mgr->registerTask(&plugin, F_WATCHDOG, 0, F_WATCHDOG, 1.0f, 0, NULL, 0);
	Register(F_OLD_MAP, F_OLD_MAP, 5.0f);
	Advance(1.0f);

	CHECK(fired[F_WATCHDOG] == 1, "watchdog fired once");
	CHECK(!mgr->m_bDeferredClear, "deferral ended with the outermost frame");
	CHECK(!mgr->taskExists(F_OLD_MAP, NULL), "old map's task was cleared");
	CHECK(mgr->taskExists(F_PRECACHE, NULL), "next map's precache task survived the deferred clear");
	CHECK(mgr->taskExists(F_INIT, NULL), "next map's init task survived the deferred clear");
	CHECK(mgr->taskExists(F_INIT2, NULL), "second init task survived the deferred clear");
	CHECK(mgr->m_ActiveCount == LiveSlots(), "active count matches live tasks after the deferred clear");
	CHECK(mgr->m_ActiveCount == 3, "active count is the three next-map tasks");

	Advance(1.0f);
	CHECK(fired[F_PRECACHE] == 1 && fired[F_INIT] == 1 && fired[F_INIT2] == 1,
		"next map's tasks fire on the following frame");
	CHECK(fired[F_OLD_MAP] == 0, "old map's task never fires");
	CHECK(mgr->m_ActiveCount == 0 && LiveSlots() == 0, "count returns to zero once they complete");

	Advance(10.0f);
	CHECK(fired[F_OLD_MAP] == 0 && fired[F_WATCHDOG] == 1, "nothing from the old map fires later");

	// Freed slots are reused rather than grown.
	size_t slots = mgr->m_Tasks.length();
	Register(F_PLAIN, F_PLAIN, 0.5f);
	CHECK(mgr->m_Tasks.length() == slots, "a later task reuses a freed slot");
	Advance(1.0f);
	CHECK(fired[F_PLAIN] == 1, "task registered after the change fires");
	CHECK(mgr->m_ActiveCount == LiveSlots(), "active count still exact");

	// ---------------- control: console changelevel, outside any task ----------------
	Reset();
	Register(F_OLD_MAP, F_OLD_MAP, 5.0f);
	mgr->clear();
	CHECK(mgr->m_Tasks.length() == 0, "an undeferred clear destroys the vector");
	Register(F_INIT, F_INIT, 0.5f);
	Advance(1.0f);
	CHECK(fired[F_INIT] == 1 && fired[F_OLD_MAP] == 0, "control: init task fires, old one does not");
	CHECK(mgr->m_ActiveCount == 0 && LiveSlots() == 0, "control: count exact");

#ifdef NEGATIVE_CONTROL
	// Proves this harness can fail.
	CHECK(mgr->m_ActiveCount == 99, "deliberate failure");
#endif

	delete mgr;
	printf(fails ? "FAILED %d\n" : "ALL PASS\n", fails);
	return fails ? 1 : 0;
}
