/*
 * conflictcheck.c: Regular check of the timer conflicts
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <vdr/device.h>
#include <vdr/interface.h>
#include <vdr/osd.h>
#include <vdr/remote.h>
#include <vdr/skins.h>

#include "conflictcheck.h"
#include "conflictclient.h"
#include "plgconfig.h"

static const int messageSeconds {7};

static bool showConflictsPending {false};

//***************************************************************************
// Conflict Check
//***************************************************************************

cConflictCheck::cConflictCheck()
   : cThread("epg2vdr conflicts", true)
{
}

cConflictCheck::~cConflictCheck()
{
   Stop();
}

void cConflictCheck::requestStop()
{
   Cancel(-1);
   waitCondition.Broadcast();
}

void cConflictCheck::Stop()
{
   requestStop();
   Cancel(4);                        // a running request needs at most 3 seconds and is aborted before
}

void cConflictCheck::trigger()
{
   cMutexLock lock(&mutex);

   triggered = true;
   waitCondition.Broadcast();
}

//***************************************************************************
// Action
//***************************************************************************

void cConflictCheck::Action()
{
   uint64_t lastCheckAt = cTimeMs::Now();       // first check after a whole interval

   while (Running())
   {
      bool regular {true};

      {
         cMutexLock lock(&mutex);

         if (!triggered)
            waitCondition.TimedWait(mutex, 1000);

         if (!Epg2VdrConfig.shareInWeb || Epg2VdrConfig.conflictCheckInterval <= 0)
         {
            triggered = false;
            lastCheckAt = cTimeMs::Now();
            continue;
         }

         if (!triggered && cTimeMs::Now() - lastCheckAt < (uint64_t)Epg2VdrConfig.conflictCheckInterval * 60 * 1000)
            continue;

         regular = !triggered;
         triggered = false;
      }

      if (!Running())
         break;

      check(regular);
      lastCheckAt = cTimeMs::Now();
   }
}

void cConflictCheck::check(bool regular)
{
   TimerConflicts conflicts;
   cConflictClient::Result result = cConflictClient().fetch(conflicts, [this]() { return !Running(); });

   if (result == cConflictClient::crNotSupported || !Running())
      return;

   bool reachable = result == cConflictClient::crOk;

   if (reachable && !wasReachable)
      tell(0, "Timer conflicts of epghttpd available again");
   else if (!reachable && wasReachable)
      tell(0, "Error: Can't get the timer conflicts of epghttpd");

   wasReachable = reachable;
   conflicts = upcomingConflicts(conflicts, Epg2VdrConfig.uuid, time(0));
   removeContained(conflicts);

   if (reachable)
      tell(2, "Timer conflict check done, %d upcoming conflicts", (int)conflicts.size());

   if (!reachable && !regular)
      return;                               // only the regular checks count for the message

   cMutexLock lock(&mutex);

   cConflictCheckState::Report report = state.result(reachable, !conflicts.empty());

   // replaces a message which wasn't shown yet, but the one about epghttpd comes only once

   if (!reachable && report == cConflictCheckState::crNone && message == cConflictCheckState::crUnreachable)
      return;

   message = report;
   messageConflicts = conflicts;
   messageDelayed = false;
}

//***************************************************************************
// Process Message
//***************************************************************************

void cConflictCheck::processMessage()
{
   cConflictCheckState::Report report;
   TimerConflicts conflicts;

   {
      cMutexLock lock(&mutex);

      if (message == cConflictCheckState::crNone)
         return;

      if (Skins.IsOpen() || cOsd::IsOpen())
      {
         messageDelayed = true;
         return;
      }

      report = message;
      message = cConflictCheckState::crNone;

      if (report == cConflictCheckState::crConflicts)
      {
         // the OSD was open? The conflicts may be solved meanwhile, check again

         if (messageDelayed)
         {
            triggered = true;
            waitCondition.Broadcast();
            return;
         }

         conflicts = upcomingConflicts(messageConflicts, Epg2VdrConfig.uuid, time(0));
      }
   }

   if (report == cConflictCheckState::crUnreachable)
   {
      Skins.QueueMessage(mtWarning, tr("Timer conflicts can't be checked: epghttpd not reachable"), messageSeconds);
      return;
   }

   if (conflicts.empty())
      return;

   if (Epg2VdrConfig.conflictNotWhileReplaying && cDevice::PrimaryDevice()->Replaying()
       && conflicts.front().start - time(0) > 2 * tmeSecondsPerHour)
      return;

   askConflictQuestion(conflicts);
}

//***************************************************************************
// Conflict Question
//***************************************************************************

cString conflictQuestion(const TimerConflicts& conflicts)
{
   if (conflicts.empty())
      return "";

   int count = conflicts.size();
   bool onlyLiveTuner {true};
   time_t first = conflicts.front().start;

   for (const auto& conflict : conflicts)
   {
      onlyLiveTuner = onlyLiveTuner && conflict.liveTuner;
      first = std::min(first, conflict.start);
   }

   cString at = DayDateTime(first);

   if (onlyLiveTuner)
      return cString::sprintf(tr("No tuner free for live TV at %s! Show it?"), *at);

   if (count == 1)
      return cString::sprintf(tr("Timer conflict at %s! Show it?"), *at);

   return cString::sprintf(tr("%d timer conflicts! First at %s. Show them?"), count, *at);
}

//***************************************************************************
// Ask Conflict Question
//  - the conflicts are shown by MainMenuAction(), VDR closes an open menu before
//***************************************************************************

bool askConflictQuestion(const TimerConflicts& conflicts)
{
   if (!Interface->Confirm(conflictQuestion(conflicts), messageSeconds))
      return false;

   showConflictsPending = cRemote::CallPlugin("epg2vdr");

   return showConflictsPending;
}

bool takeShowConflicts()
{
   bool pending = showConflictsPending;

   showConflictsPending = false;

   return pending;
}
