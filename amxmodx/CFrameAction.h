#ifndef FRAMEACTION_H
#define FRAMEACTION_H

#include "amxmodx.h"
#include <amtl/am-deque.h>
#include <amtl/am-autoptr.h>

class CFrameActionMngr
{
public:

	class CFrameAction
	{
	public:
		CFrameAction(int callbackForward, cell callbackData) :
			m_callbackForward(callbackForward),
			m_callbackData(callbackData)
		{

		}

		~CFrameAction()
		{
			unregisterSPForward(m_callbackForward);
		}

		void Execute()
		{
			executeForwards(m_callbackForward, m_callbackData);
		}

	public:
		int m_callbackForward;
		cell m_callbackData;
	};

public:

	void AddFrameAction(int callbackForward, cell callbackData)
	{
		m_requestedFrames.append(new CFrameAction(callbackForward, callbackData));
	}

	void ExecuteFrameCallbacks()
	{
		// In case a frame callback requests another frame, newly added frames won't be executed this way
		int callbacksToRun = m_requestedFrames.length();
		// A callback that changes map runs clear() and the next map's plugin_init before it returns.
		const unsigned int generation = m_generation;
		while (callbacksToRun-- && generation == m_generation && !m_requestedFrames.empty())
		{
			ke::AutoPtr<CFrameAction> action = ke::Move(m_requestedFrames.front());
			m_requestedFrames.popFront();
			action->Execute();
		}
	}

	void clear()
	{
		m_generation++;
		int count = m_requestedFrames.length();
		while (count--)
		{
			m_requestedFrames.popFront();
		}
	}

private:
	ke::Deque<ke::AutoPtr<CFrameAction>> m_requestedFrames;
	unsigned int m_generation = 0;

};

#endif // FRAMEACTION_H
