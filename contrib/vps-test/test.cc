/*
 * test of the VPS functions of ttools.c with the real classes of VDR
 *
 *   the timers of a short event with a longer neighbour have to follow the
 *   event requested by the database, not the one VDR has assigned
 */

#include "../../update.h"
#include "../../ttools.h"

const char* logPrefix = "test: ";    // defined by epg2vdr.c

static int failed = 0;

static void is(const char* name, bool ok)
{
   printf("%s - %s\n", ok ? "ok  " : "FAIL", name);
   failed += !ok;
}

static time_t base;

static cEvent* add(cSchedule* s, tEventID id, int start, int minutes, bool vps)
{
   cEvent* e = new cEvent(id);

   e->SetStartTime(base + start * 60);
   e->SetDuration(minutes * 60);
   e->SetTitle(*cString::sprintf("event %u", id));
   if (vps) e->SetVps(base + start * 60);
   return s->AddEvent(e);
}

static int hhmm(const cEvent* e)
{
   struct tm t;
   time_t v = e->Vps();
   localtime_r(&v, &t);
   return t.tm_hour * 100 + t.tm_min;
}

int main()
{
   cEpgConfig::loglevel = -1;
   base = cTimer::SetTime(time(0) + 2 * 86400, 0) + 12 * 3600;
   Setup.MarginStart = Setup.MarginStop = 15;

   cChannel* channel = new cChannel;
   channel->Parse("Test:11494:HC23M5O35P0S1:S19.2E:22000:5101:5102:5104:0:10301:1:1019:0");

   {
      LOCK_CHANNELS_WRITE;
      Channels->Add(channel);
      Channels->ReNumber();
   }

   LOCK_TIMERS_WRITE;
   LOCK_CHANNELS_READ;
   LOCK_SCHEDULES_WRITE;

   cSchedule* s = (cSchedule*)Schedules->GetSchedule(channel, true);

   // requested event 2 (10 minutes), its neighbour 1 is longer and within the margin

   cEvent* neighbour = add(s, 1, -15, 15, true);
   cEvent* wanted = add(s, 2, 0, 10, true);
   add(s, 3, 10, 90, true);

   // existing timer is switched to VPS

   cTimer* timer = new cTimer(wanted);
   Timers->Add(timer);
   timer->SetEvent(0);                          // the constructor assigns the given one
   s->SetModified();
   timer->SetEventFromSchedule(Schedules);
   is("precondition, VDR assigns the neighbour", timer->Event() == neighbour);

   setVpsOfTimer(timer, wanted, true, false);
   is("VPS is set", timer->HasFlags(tfVps) && timer->Start() == hhmm(wanted));
   is("event of the timer is the wanted one", timer->Event() == wanted);
   adjustVpsTimers(Timers, s);
   is("still the wanted one after a refresh", timer->Start() == hhmm(wanted));

   setVpsOfTimer(timer, wanted, false, true);
   is("switched off, margins are back", !timer->HasFlags(tfVps) && timer->Start() != hhmm(wanted));
   is("switched off, no tags left", contentOfTag(timer, "vpsevent", nullptr, 0) != success && !isVpsWanted(timer));

   // the VPS time comes later

   wanted->SetVps(0);
   cTimer* late = new cTimer(wanted);
   Timers->Add(late);
   setVpsOfTimer(late, wanted, true, false);
   is("waits for the VPS time", !late->HasFlags(tfVps) && isVpsWanted(late));
   late->SetEvent(neighbour);
   adjustVpsTimers(Timers, s);
   is("neighbour isn't used", !late->HasFlags(tfVps) && isVpsWanted(late));
   wanted->SetVps(wanted->StartTime());
   adjustVpsTimers(Timers, s);
   is("VPS of the wanted event", late->HasFlags(tfVps) && late->Start() == hhmm(wanted) && late->Event() == wanted);

   // the requested event has gone -> don't touch the timer

   int start = late->Start();
   late->SetEvent(neighbour);
   timer->SetEvent(0);
   s->DelEvent(wanted);
   adjustVpsTimers(Timers, s);
   is("event is gone, times stay", late->HasFlags(tfVps) && late->Start() == start);

   // the event got an other id by the merge with an external one, VDR has assigned the neighbour

   const tChannelID id = channel->GetChannelID();
   cEvent* merged = add(s, 20, 0, 12, true);
   late->SetEvent(neighbour);
   is("other id isn't moved", moveVpsEvent(Timers, id, 7, 20) == 0);
   is("other channel isn't moved", moveVpsEvent(Timers, tChannelID::FromString("S19.2E-1-1-1"), 2, 20) == 0);
   is("id of the event is moved", moveVpsEvent(Timers, id, 2, 20) == 1);
   merged->SetVps(base + 45 * 60);
   adjustVpsTimers(Timers, s);
   is("timer follows the event with the new id", late->Event() == merged && late->Start() == hhmm(merged) && late->Start() != start);

   // replacement of a removed event

   add(s, 30, 200, 60, true);
   add(s, 31, 260, 10, true);
   add(s, 32, 270, 50, true);
   const time_t t = base + 200 * 60;
   auto idOf = [](const cEvent* e) { return e ? e->EventID() : 0; };
   is("replaced by the event at the same time", idOf(getReplacementOf(s, 99, t, 3600)) == 30);
   is("replaced, starts 4 minutes later", idOf(getReplacementOf(s, 99, t - 240, 3600)) == 30);
   is("replaced, starts 6 minutes later: an other one", idOf(getReplacementOf(s, 99, t - 360, 3600)) == 0);
   is("short event before a long one isn't replaced by it", idOf(getReplacementOf(s, 99, t - 240, 240)) == 0);
   is("short event isn't replaced by its neighbour", idOf(getReplacementOf(s, 99, t + 3600, 600)) == 31);
   is("the event is back again", idOf(getReplacementOf(s, 32, t, 3600)) == 32);
   is("nothing at this time", idOf(getReplacementOf(s, 99, t + 86400, 3600)) == 0);

   // VPS timer created at the VDR itself, without a tag

   cTimer* own = new cTimer(neighbour);
   Timers->Add(own);
   own->SetFlags(tfVps);
   own->SetEvent(neighbour);
   adjustVpsTimers(Timers, s);
   is("own VPS timer of VDR follows its event", own->HasFlags(tfVps) && own->Start() == hhmm(neighbour));

   // long texts in aux

   cTimer* longAux = new cTimer(neighbour);
   std::string text(3000, 'x');
   setTagTo(longAux, "expression", text.c_str());
   setTagTo(longAux, "timerid", 4711);
   char small[20+TB] {};
   int timerid = 0;
   contentOfTag(longAux, "timerid", timerid);
   is("tag behind a long one", timerid == 4711);
   contentOfTag(longAux, "expression", small, 20);
   is("result is limited to the buffer", strlen(small) <= 20);

   printf("%d failed\n", failed);
   fflush(stdout);
   _exit(failed != 0);
}
