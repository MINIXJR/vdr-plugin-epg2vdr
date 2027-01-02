/*
 * menuconflicts.c: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <vdr/menu.h>
#include <vdr/interface.h>

#include "lib/vdrlocks.h"
#include "conflictclient.h"
#include "menu.h"

//***************************************************************************
// Names
//***************************************************************************

// timer named by its file

static std::string timerName(const TimerConflict::Timer& timer)
{
   std::string name = timer.file;

   for (size_t pos = name.find(FOLDERDELIMCHAR); pos != std::string::npos; pos = name.find(FOLDERDELIMCHAR, pos + 3))
      name.replace(pos, 1, " / ");

   return name;
}

// the reasons as listed at the web interface

static std::string reasonText(const TimerConflict::Option& option)
{
   if (option.reason == "devices")
      return tr("VDR reports no devices");
   if (option.reason == "channel")
      return tr("Channel not receivable");
   if (option.reason == "livetuner")
      return tr("No tuner free for live TV");
   if (option.reason == "wakeup")
      return tr("Can't be woken up");
   if (option.reason == "running")
      return tr("Already recording");
   if (option.reason != "conflict")
      return option.reason;

   std::string names;

   for (const auto& timer : option.conflicting)
      names += (names.empty() ? "" : ", ") + timerName(timer);

   return *cString::sprintf(tr("Conflict with %s"), names.c_str());
}

//***************************************************************************
// Conflict Item
//***************************************************************************

class cMenuEpgConflicts::cConflictItem : public cOsdItem
{
   public:

      cConflictItem(const TimerConflict* aConflict, const TimerConflict::Timer& aTimer)
         : conflict(aConflict), timer(aTimer)
      {
         const TimerConflict::Option* proposal = conflict->proposalFor(timer.id);
         const TimerConflict::Moving* moving = conflict->movingFor(timer.id);
         const char* vdrName = moving ? moving->vdrName.c_str() : proposal ? proposal->vdrName.c_str() : "";

         SetText(cString::sprintf("%s-%s\t%s%s\t%s", *TimeString(timer.start), *TimeString(timer.end),
                                  moving || proposal ? "-> " : "", vdrName, timerName(timer).c_str()));
      }

      const TimerConflict* conflict;
      const TimerConflict::Timer& timer;
      bool hasEvent {false};
      bool movable {false};
};

//***************************************************************************
// Move Menu
//  - the VDRs to which a timer can be moved, the others with the reason
//***************************************************************************

class cMenuEpgConflicts::cMoveMenu : public cOsdMenu
{
   public:

      cMoveMenu(cMenuDb* db, const cConflictItem* item)
         : cOsdMenu(tr("Move timer to"), 14),
           menuDb(db),
           timerId(item->timer.id),
           options(item->conflict->optionsFor(item->timer.id))
      {
         SetMenuCategory(mcTimerEdit);      // plain text items, with mcTimer skindesigner draws only real timers

         for (const auto& option : options)
         {
            std::string text;

            if (!option.fits)
               text = reasonText(option);
            else
            {
               if (option.wakeup)
                  text = tr("will be woken up");
               if (!option.solves)
                  text += std::string(text.empty() ? "" : ", ") + tr("doesn't solve the conflict alone");
            }

            Add(new cOsdItem(cString::sprintf("%s\t%s", option.vdrName.c_str(), text.c_str()), osUnknown, option.fits));
         }

         Display();
      }

      virtual eOSState ProcessKey(eKeys Key)
      {
         eOSState state = cOsdMenu::ProcessKey(Key);

         if (state != osUnknown)
            return state;

         if (Key != kOk)
            return osContinue;

         if (Current() < 0 || Current() >= (int)options.size() || !options[Current()].fits)
            return osContinue;

         if (menuDb->moveTimer(timerId, options[Current()].vdrUuid.c_str()) != success)
            Skins.Message(mtError, tr("Timer not found or already recording"));

         return osBack;
      }

   private:

      cMenuDb* menuDb {};
      long timerId {na};
      std::vector<TimerConflict::Option> options;
};

//***************************************************************************
// Class cMenuEpgConflicts
//***************************************************************************

cMenuEpgConflicts::cMenuEpgConflicts()
   : cOsdMenu(tr("Timer conflicts"), 12, 14)
{
   menuDb = new cMenuDb;
   SetMenuCategory(mcTimerEdit);      // plain text items, with mcTimer skindesigner draws only real timers
   refresh();
}

cMenuEpgConflicts::~cMenuEpgConflicts()
{
   Clear();                  // the items refer to the conflicts
   delete menuDb;
}

//***************************************************************************
// Refresh
//***************************************************************************

void cMenuEpgConflicts::addText(const char* text)
{
   Add(new cOsdItem(text, osUnknown, false));
}

void cMenuEpgConflicts::refresh()
{
   const cConflictItem* selected = currentItem();
   long lastId = selected ? selected->timer.id : (long)na;
   time_t lastStart = selected ? selected->conflict->start : 0;
   int lastIndex = Current();
   cOsdItem* current {};

   Clear();

   switch (cConflictClient().fetch(conflicts))
   {
      case cConflictClient::crNotSupported:
         addText(tr("Timer conflicts need a newer version of epghttpd"));
         break;

      case cConflictClient::crNotReachable:
         addText(tr("epghttpd not reachable"));
         break;

      case cConflictClient::crOk:
         if (conflicts.empty())
            addText(tr("No timer conflicts"));
   }

   removeContained(conflicts);

   for (const auto& conflict : conflicts)
   {
      menuDb->vdrDb->clear();
      menuDb->vdrDb->setValue("UUID", conflict.vdrUuid.c_str());

      const char* vdrName = menuDb->vdrDb->find() ? menuDb->vdrDb->getStrValue("NAME") : "";

      cString note = "";

      if (!conflict.moving.empty())
         note = cString::sprintf(tr("is being moved to %s"), conflict.movingTo().c_str());
      else if (conflict.liveTuner)
         note = tr("No tuner free for live TV");

      addText(cString::sprintf("%s  %s%s%s", *DayDateTime(conflict.start), vdrName, isempty(*note) ? "" : " - ", *note));

      menuDb->vdrDb->reset();

      for (const auto& timer : conflict.timers)
      {
         cConflictItem* item = new cConflictItem(&conflict, timer);

         menuDb->timerDb->clear();
         menuDb->timerDb->setValue("ID", timer.id);

         if (menuDb->selectTimerById->find())
         {
            item->hasEvent = menuDb->timerDb->getIntValue("EVENTID") > 0;
            item->movable = timer.start > time(0) && !menuDb->timerDb->hasCharValue("STATE", tsRunning)
               && !conflict.optionsFor(timer.id).empty();
         }

         menuDb->selectTimerById->freeResult();
         Add(item);

         // keep the selection, a timer may be part of several conflicts

         if (timer.id == lastId && (!current || conflict.start == lastStart))
            current = item;
      }
   }

   if (!current && lastIndex >= 0)
      current = Get(std::min(lastIndex, Count() - 1));

   if (!current || !current->Selectable())
   {
      cOsdItem* item = current ? current : First();

      while (item && !item->Selectable())
         item = Next(item);

      current = item;
   }

   if (current)
      SetCurrent(current);

   helpKeys = na;
   setHelpKeys();
   Display();
}

cMenuEpgConflicts::cConflictItem* cMenuEpgConflicts::currentItem()
{
   return dynamic_cast<cConflictItem*>(Get(Current()));
}

void cMenuEpgConflicts::setHelpKeys()
{
   const cConflictItem* item = currentItem();
   int newHelpKeys = !item ? 0 : 1 + (item->movable ? 2 : 0) + (item->hasEvent ? 4 : 0);

   if (newHelpKeys == helpKeys)
      return;

   helpKeys = newHelpKeys;
   SetHelp(item && item->movable ? tr("Button$Move") : 0,
           item ? tr("Button$Off") : 0,
           item ? tr("Button$Delete") : 0,
           item && item->hasEvent ? tr("Button$Repeats") : 0);
}

//***************************************************************************
// Actions
//***************************************************************************

eOSState cMenuEpgConflicts::changed()
{
   usleep(300000);           // give VDRs a chance to process the request
   refresh();

   return osContinue;
}

eOSState cMenuEpgConflicts::notFound()
{
   Skins.Message(mtError, tr("Timer not found or already recording"));

   return changed();
}

eOSState cMenuEpgConflicts::move()
{
   const cConflictItem* item = currentItem();

   if (!item || !item->movable)
      return osContinue;

   const TimerConflict::Option* proposal = item->conflict->proposalFor(item->timer.id);

   if (!proposal)
      return AddSubMenu(new cMoveMenu(menuDb, item));

   if (!Interface->Confirm(cString::sprintf(proposal->wakeup ? tr("Move to %s (will be woken up)?") : tr("Move to %s?"),
                                            proposal->vdrName.c_str())))
      return osContinue;

   return menuDb->moveTimer(item->timer.id, proposal->vdrUuid.c_str()) == success ? changed() : notFound();
}

eOSState cMenuEpgConflicts::switchOff()
{
   const cConflictItem* item = currentItem();

   if (!item)
      return osContinue;

   cEpgTimer* timer = menuDb->loadTimer(item->timer.id);
   int status = fail;

   // only off, not on again if it was switched off meanwhile

   if (timer && timer->HasFlags(tfActive))
      status = menuDb->toggleTimer(timer->TimerId(), timer->VdrUuid());

   delete timer;

   return status == success ? changed() : notFound();
}

eOSState cMenuEpgConflicts::remove()
{
   const cConflictItem* item = currentItem();

   if (!item)
      return osContinue;

   cEpgTimer* timer = menuDb->loadTimer(item->timer.id);

   if (!timer)
      return notFound();

   int status = menuDb->confirmDeleteTimer(timer);

   delete timer;

   return status == ignore ? osContinue : changed();
}

eOSState cMenuEpgConflicts::edit()
{
   const cConflictItem* item = currentItem();

   if (!item)
      return osContinue;

   cEpgTimer* timer = menuDb->loadTimer(item->timer.id);

   if (!timer || !timer->Channel())
   {
      delete timer;
      return notFound();
   }

   eOSState state = AddSubMenu(new cMenuEpgEditTimer(menuDb, timer, no, no));    // takes a copy of the data

   delete timer;

   return state;
}

eOSState cMenuEpgConflicts::info()
{
   const cConflictItem* item = currentItem();
   cEpgTimer* timer = item && item->hasEvent ? menuDb->loadTimer(item->timer.id) : nullptr;
   eOSState state {osContinue};

   if (timer && timer->Event())
   {
#if defined (APIVERSNUM) && (APIVERSNUM >= 20301)
      LOCK_TIMERS_READ;
      LOCK_CHANNELS_READ;
      LOCK_SCHEDULES_READ;     // like cMenuEpgTimers::info(), the event is accessed
      state = AddSubMenu(new cMenuEvent(Timers, Channels, timer->Event()));
#else
      state = AddSubMenu(new cMenuEvent(timer->Event()));
#endif
   }

   delete timer;

   return state;
}

eOSState cMenuEpgConflicts::repeats()
{
   const cConflictItem* item = currentItem();
   cEpgTimer* timer = item && item->hasEvent ? menuDb->loadTimer(item->timer.id) : nullptr;
   eOSState state {osContinue};

   if (timer && timer->Event())
      state = AddSubMenu(new cMenuEpgWhatsOn(timer->Event()));

   delete timer;

   return state;
}

//***************************************************************************
// Process Key
//***************************************************************************

eOSState cMenuEpgConflicts::ProcessKey(eKeys Key)
{
   bool hadSubMenu = HasSubMenu();
   eOSState state = cOsdMenu::ProcessKey(Key);

   if (hadSubMenu)
      return !HasSubMenu() && state == osContinue ? changed() : state;

   if (state == osUnknown)
   {
      switch (Key)
      {
         case kOk:     state = edit();      break;
         case kInfo:   state = info();      break;
         case kRed:    state = move();      break;
         case kGreen:  state = switchOff(); break;
         case kYellow: state = remove();    break;
         case kBlue:   state = repeats();   break;

         default: break;
      }
   }

   if (Key != kNone && !HasSubMenu())
      setHelpKeys();

   return state;
}
