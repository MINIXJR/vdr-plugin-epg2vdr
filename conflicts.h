/*
 * conflicts.h: Timer conflicts of epghttpd
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#pragma once

#include <time.h>

#include <string>
#include <vector>

#include "lib/common.h"

//***************************************************************************
// Timer Conflict
//  - conflicts as calculated by epghttpd (data/timerconflicts), used without
//    any access to VDR or the database
//***************************************************************************

struct TimerConflict
{
   struct Timer
   {
      long id {na};
      std::string channelId;
      std::string file;
      time_t start {0};
      time_t end {0};
   };

   // move of one of the timers to an other VDR

   struct Option
   {
      long timerId {na};
      std::string vdrUuid;
      std::string vdrName;
      bool fits {false};
      std::string reason;               // why it doesn't fit: devices, channel, conflict, livetuner, wakeup or running
      bool wakeup {false};              // the VDR is off, epgd wakes it up
      bool solves {false};              // the move solves the conflict
      std::vector<Timer> conflicting;   // timers of the reason 'conflict'
   };

   // pending move of one of the timers, epgd has started it but the VDR hasn't taken the timer yet

   struct Moving
   {
      long timerId {na};
      std::string vdrUuid;
      std::string vdrName;
   };

   std::string vdrUuid;
   time_t start {0};
   bool liveTuner {false};              // no tuner free for live TV
   std::vector<Timer> timers;
   std::vector<Option> options;
   int proposal {na};                   // index in options
   std::vector<Moving> moving;          // pending moves which solve the conflict, empty if they don't

   const Option* proposalFor(long timerId) const;         // proposed move of this timer
   std::vector<Option> optionsFor(long timerId) const;    // fitting ones first
   const Moving* movingFor(long timerId) const;           // pending move of this timer
   std::string movingTo() const;                          // names of the VDRs of the pending moves
};

typedef std::vector<TimerConflict> TimerConflicts;

int parseConflicts(const char* json, TimerConflicts& conflicts);

// remove conflicts which are part of a larger one of the same VDR, sort by start

void removeContained(TimerConflicts& conflicts);

// conflicts of the VDR which start after 'now' and aren't solved by a pending move

TimerConflicts upcomingConflicts(const TimerConflicts& conflicts, const char* vdrUuid, time_t now);

// first upcoming conflict of the timer (at any VDR) which isn't solved by a pending move

const TimerConflict* conflictOfTimer(const TimerConflicts& conflicts, long timerId, time_t now);

//***************************************************************************
// Conflict Check State
//  - what to report after a regular check
//***************************************************************************

class cConflictCheckState
{
   public:

      enum Report
      {
         crNone,
         crConflicts,
         crUnreachable        // once, after some failures in a row
      };

      Report result(bool reachable, bool conflicts);

   private:

      static const int maxFailures {3};
      int failures {0};
};
