/*
 * conflicts.c: Timer conflicts of epghttpd
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <string.h>
#include <jansson.h>

#include <algorithm>

#include "conflicts.h"

//***************************************************************************
// Timer Conflict
//***************************************************************************

const TimerConflict::Option* TimerConflict::proposalFor(long timerId) const
{
   if (proposal < 0 || proposal >= (int)options.size() || options[proposal].timerId != timerId)
      return nullptr;

   return &options[proposal];
}

std::vector<TimerConflict::Option> TimerConflict::optionsFor(long timerId) const
{
   std::vector<Option> result;

   for (const auto& option : options)
      if (option.timerId == timerId)
         result.push_back(option);

   std::stable_partition(result.begin(), result.end(), [](const Option& o) { return o.fits; });

   return result;
}

const TimerConflict::Moving* TimerConflict::movingFor(long timerId) const
{
   for (const auto& m : moving)
      if (m.timerId == timerId)
         return &m;

   return nullptr;
}

std::string TimerConflict::movingTo() const
{
   std::vector<std::string> names;
   std::string result;

   for (const auto& m : moving)
   {
      if (std::find(names.begin(), names.end(), m.vdrName) != names.end())
         continue;

      names.push_back(m.vdrName);
      result += (result.empty() ? "" : ", ") + m.vdrName;
   }

   return result;
}

//***************************************************************************
// Parse
//***************************************************************************

static std::string stringOf(json_t* obj, const char* name)
{
   const char* value = json_string_value(json_object_get(obj, name));

   return value ? value : "";
}

static int parseTimers(json_t* array, std::vector<TimerConflict::Timer>& timers)
{
   size_t i;
   json_t* obj;

   json_array_foreach(array, i, obj)
   {
      TimerConflict::Timer timer;

      if (!json_is_integer(json_object_get(obj, "id")))
         return fail;

      timer.id = json_integer_value(json_object_get(obj, "id"));
      timer.channelId = stringOf(obj, "channelid");
      timer.file = stringOf(obj, "file");
      timer.start = json_integer_value(json_object_get(obj, "start"));
      timer.end = json_integer_value(json_object_get(obj, "end"));
      timers.push_back(timer);
   }

   return success;
}

static int parseConflict(json_t* obj, TimerConflict& conflict)
{
   size_t i;
   json_t* oOption;
   json_t* oMove;

   if (!json_is_integer(json_object_get(obj, "start")))
      return fail;

   conflict.vdrUuid = stringOf(obj, "vdruuid");
   conflict.start = json_integer_value(json_object_get(obj, "start"));
   conflict.liveTuner = stringOf(obj, "kind") == "livetuner";

   if (parseTimers(json_object_get(obj, "timers"), conflict.timers) != success || conflict.timers.empty())
      return fail;

   json_array_foreach(json_object_get(obj, "options"), i, oOption)
   {
      TimerConflict::Option option;

      option.timerId = json_integer_value(json_object_get(oOption, "id"));
      option.vdrUuid = stringOf(oOption, "vdruuid");
      option.vdrName = stringOf(oOption, "vdrname");
      option.fits = json_is_true(json_object_get(oOption, "fits"));
      option.reason = stringOf(oOption, "reason");
      option.wakeup = json_is_true(json_object_get(oOption, "wakeup"));
      option.solves = json_is_true(json_object_get(oOption, "solves"));

      if (parseTimers(json_object_get(oOption, "conflicting"), option.conflicting) != success)
         return fail;

      conflict.options.push_back(option);
   }

   json_array_foreach(json_object_get(obj, "moving"), i, oMove)       // missing with an older epghttpd
   {
      TimerConflict::Moving moving;

      moving.timerId = json_integer_value(json_object_get(oMove, "id"));
      moving.vdrUuid = stringOf(oMove, "vdruuid");
      moving.vdrName = stringOf(oMove, "vdrname");
      conflict.moving.push_back(moving);
   }

   // take only a proposal which can be performed

   json_t* oProposal = json_object_get(obj, "proposal");
   json_int_t proposal = json_is_integer(oProposal) ? json_integer_value(oProposal) : -1;

   if (proposal >= 0 && proposal < (json_int_t)conflict.options.size())
   {
      const TimerConflict::Option& option = conflict.options[proposal];

      if (option.fits && std::any_of(conflict.timers.begin(), conflict.timers.end(),
                                     [&option](const TimerConflict::Timer& t) { return t.id == option.timerId; }))
         conflict.proposal = proposal;
   }

   return success;
}

int parseConflicts(const char* json, TimerConflicts& conflicts)
{
   int status {success};
   size_t i;
   json_t* obj;
   json_error_t error;

   conflicts.clear();

   json_t* root = json ? json_loads(json, 0, &error) : nullptr;
   json_t* array = json_object_get(root, "conflicts");

   if (!json_is_array(array))
      status = fail;

   json_array_foreach(array, i, obj)
   {
      TimerConflict conflict;

      if ((status = parseConflict(obj, conflict)) != success)
         break;

      conflicts.push_back(conflict);
   }

   if (status != success)
      conflicts.clear();

   json_decref(root);

   return status;
}

//***************************************************************************
// Remove Contained
//***************************************************************************

static bool within(const TimerConflict& a, const TimerConflict& b)
{
   return std::all_of(a.timers.begin(), a.timers.end(), [&b](const TimerConflict::Timer& t)
   {
      return std::any_of(b.timers.begin(), b.timers.end(), [&t](const TimerConflict::Timer& o) { return o.id == t.id; });
   });
}

void removeContained(TimerConflicts& conflicts)
{
   TimerConflicts result;

   for (size_t i = 0; i < conflicts.size(); i++)
   {
      bool contained {false};

      for (size_t n = 0; n < conflicts.size() && !contained; n++)
         contained = n != i && conflicts[n].vdrUuid == conflicts[i].vdrUuid && within(conflicts[i], conflicts[n])
            && (!within(conflicts[n], conflicts[i]) || n < i);        // of equal ones keep the first

      if (!contained)
         result.push_back(conflicts[i]);
   }

   std::stable_sort(result.begin(), result.end(), [](const TimerConflict& a, const TimerConflict& b) { return a.start < b.start; });
   conflicts = result;
}

//***************************************************************************
// Upcoming Conflicts / Conflict Of Timer
//***************************************************************************

TimerConflicts upcomingConflicts(const TimerConflicts& conflicts, const char* vdrUuid, time_t now)
{
   TimerConflicts result;

   for (const auto& conflict : conflicts)
      if (conflict.start > now && conflict.moving.empty() && strcasecmp(conflict.vdrUuid.c_str(), vdrUuid) == 0)
         result.push_back(conflict);

   return result;
}

const TimerConflict* conflictOfTimer(const TimerConflicts& conflicts, long timerId, time_t now)
{
   const TimerConflict* result {};

   for (const auto& conflict : conflicts)
   {
      if (conflict.start <= now || !conflict.moving.empty() || (result && result->start <= conflict.start))
         continue;

      if (std::any_of(conflict.timers.begin(), conflict.timers.end(), [timerId](const TimerConflict::Timer& t) { return t.id == timerId; }))
         result = &conflict;
   }

   return result;
}

//***************************************************************************
// Conflict Check State
//***************************************************************************

cConflictCheckState::Report cConflictCheckState::result(bool reachable, bool conflicts)
{
   if (reachable)
   {
      failures = 0;
      return conflicts ? crConflicts : crNone;
   }

   return ++failures == maxFailures ? crUnreachable : crNone;
}
