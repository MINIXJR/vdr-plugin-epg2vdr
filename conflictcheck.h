/*
 * conflictcheck.h: Regular check of the timer conflicts
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#pragma once

#include <vdr/thread.h>
#include <vdr/tools.h>

#include "conflicts.h"

//***************************************************************************
// Conflict Check
//  - the thread only requests the conflicts, VDRs main thread shows the message
//    (a thread waiting for the answer of the user can't be stopped)
//***************************************************************************

class cConflictCheck : public cThread
{
   public:

      cConflictCheck();
      virtual ~cConflictCheck();

      void requestStop();            // signals the stop, doesn't wait
      void Stop();
      void trigger();                // check now
      void processMessage();         // called by VDRs main thread only

   protected:

      virtual void Action();

   private:

      void check(bool regular);

      cMutex mutex;
      cCondVar waitCondition;
      bool triggered {false};
      bool wasReachable {true};
      cConflictCheckState state;

      cConflictCheckState::Report message {cConflictCheckState::crNone};      // to be shown, protected by mutex
      TimerConflicts messageConflicts;
      bool messageDelayed {false};      // the OSD was open
};

//***************************************************************************
// Tools (main thread only)
//***************************************************************************

cString conflictQuestion(const TimerConflicts& conflicts);
bool askConflictQuestion(const TimerConflicts& conflicts);    // true if the conflicts will be shown
bool takeShowConflicts();                                     // has MainMenuAction() to show the conflicts?
