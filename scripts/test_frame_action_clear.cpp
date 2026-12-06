// Exercises CFrameActionMngr when a RequestFrame callback changes map: the engine runs
// the teardown clear() and the next map's plugin_init before the callback returns. Built
// and run by ci.yml: once with -DNEGATIVE_CONTROL, which must FAIL, once against the
// pre-fix ExecuteFrameCallbacks(), which must FAIL, and once as shipped, which must pass.
//
// CFrameAction.h is included directly against stubs for the two forward calls it makes,
// so the real deque, clear() and loop run here without a server.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

typedef int cell;
typedef void (*ActionFn)(cell data);
static ActionFn g_funcs[32];
static int g_unregistered[32];

void unregisterSPForward(int id)
{
	if (id >= 0 && id < 32)
		g_unregistered[id]++;
}
cell executeForwards(int id, ...)
{
	va_list ap;
	va_start(ap, id);
	cell data = va_arg(ap, cell);
	va_end(ap);
	if (id >= 0 && id < 32 && g_funcs[id])
		g_funcs[id](data);
	return 0;
}

// Skip the real amxmodx.h; the declarations above are all CFrameAction.h uses from it.
#define AMXMODX_H
#define private public
#ifndef CFRAMEACTION_SRC
#define CFRAMEACTION_SRC "../amxmodx/CFrameAction.h"
#endif
#include CFRAMEACTION_SRC
#undef private

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

static CFrameActionMngr *mgr;
static int fired[32];

enum { F_MAPCHANGE = 1, F_OLD_A, F_OLD_B, F_NEW_INIT, F_PLAIN, F_SELF_REQUEST, F_SELF_NEXT };

static void Count(cell data) { fired[data]++; }

static void Request(int func)
{
	g_funcs[func] = Count;
	mgr->AddFrameAction(func, func);
}

// server_cmd("map") + server_exec() inside the callback: the teardown clears every
// queued action, then the next map's plugin_init requests a frame, all before return.
static void MapChange(cell data)
{
	fired[data]++;
	mgr->clear();
	Request(F_NEW_INIT);
}

static void SelfRequest(cell data)
{
	fired[data]++;
	Request(F_SELF_NEXT);
}

static void Reset()
{
	memset(fired, 0, sizeof(fired));
	memset(g_funcs, 0, sizeof(g_funcs));
	memset(g_unregistered, 0, sizeof(g_unregistered));
	delete mgr;
	mgr = new CFrameActionMngr();
}

static void TestMapChangeInsideCallback()
{
	Reset();
	g_funcs[F_MAPCHANGE] = MapChange;
	mgr->AddFrameAction(F_MAPCHANGE, F_MAPCHANGE);
	Request(F_OLD_A);
	Request(F_OLD_B);

	mgr->ExecuteFrameCallbacks();

	CHECK(fired[F_MAPCHANGE] == 1, "the map-changing action ran once");
	CHECK(fired[F_OLD_A] == 0 && fired[F_OLD_B] == 0,
		"actions the old map queued ran after the map-change clear dropped them");
	CHECK(fired[F_NEW_INIT] == 0, "the new map's action ran in the frame that changed map");
	CHECK(g_unregistered[F_OLD_A] == 1 && g_unregistered[F_OLD_B] == 1,
		"each dropped action's forward is released exactly once");
	CHECK(mgr->m_requestedFrames.length() == 1, "the queue holds only the new map's action");

	mgr->ExecuteFrameCallbacks();
	CHECK(fired[F_NEW_INIT] == 1, "the new map's action runs on the next frame");
	CHECK(mgr->m_requestedFrames.empty(), "the queue drains");
}

static void TestPlainFrame()
{
	Reset();
	Request(F_PLAIN);
	Request(F_OLD_A);
	g_funcs[F_SELF_REQUEST] = SelfRequest;
	mgr->AddFrameAction(F_SELF_REQUEST, F_SELF_REQUEST);

	mgr->ExecuteFrameCallbacks();
	CHECK(fired[F_PLAIN] == 1 && fired[F_OLD_A] == 1 && fired[F_SELF_REQUEST] == 1,
		"every action queued before the frame runs in it");
	CHECK(fired[F_SELF_NEXT] == 0, "an action requested during the frame waits for the next one");

	mgr->ExecuteFrameCallbacks();
	CHECK(fired[F_SELF_NEXT] == 1, "the requested action runs on the next frame");
}

int main()
{
	TestMapChangeInsideCallback();
	TestPlainFrame();
#ifdef NEGATIVE_CONTROL
	CHECK(false, "negative control");
#endif
	if (fails)
	{
		printf("%d check(s) FAILED\n", fails);
		return 1;
	}
	printf("ALL PASS\n");
	return 0;
}
