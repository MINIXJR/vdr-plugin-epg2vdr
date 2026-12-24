/*
 * rulestest.c: test plugin, hands events over to the EPG handlers like the EIT filter of VDR
 *
 *   PLUG rulestest SEND <channel id>|<table id>|<version>|<event id>|<start>|<duration>|<title>|<shorttext>|<description>|<content>
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <string>
#include <vector>

#include <vdr/plugin.h>
#include <vdr/device.h>
#include <vdr/epg.h>

// VDR needs a device

class cTestDevice : public cDevice
{
   public:

      virtual bool HasDecoder(void) const { return true; }
      virtual bool SetPlayMode(ePlayMode) { return true; }
      virtual int PlayVideo(const uchar*, int length) { return length; }
      virtual int PlayAudio(const uchar*, int length, uchar) { return length; }
      virtual bool Poll(cPoller&, int) { return true; }
};

class cPluginRulestest : public cPlugin
{
   public:

      const char* Version(void)     { return "1"; }
      const char* Description(void) { return "Test of the EPG rules"; }
      bool Initialize(void)         { new cTestDevice; return true; }

      cString SVDRPCommand(const char* command, const char* option, int& replyCode)
      {
         if (strcasecmp(command, "SEND") != 0)
            return NULL;

         std::vector<std::string> v(1);

         for (const char* p = option; *p; p++)
         {
            if (*p == '|')
               v.push_back("");
            else
               v.back() += *p;
         }

         replyCode = 501;

         if (v.size() != 10)
            return "10 fields expected";

         LOCK_CHANNELS_READ;
         LOCK_SCHEDULES_WRITE;

         const cChannel* channel = Channels->GetByChannelID(tChannelID::FromString(v[0].c_str()));
         const uchar tableId = atoi(v[1].c_str());
         const uchar version = atoi(v[2].c_str());
         const tEventID eventId = atoi(v[3].c_str());
         const time_t start = atol(v[4].c_str());

         if (!channel)
            return "unknown channel";

         replyCode = 550;

         if (EpgHandlers.IgnoreChannel(channel))
            return "ignored";

         cSchedule* schedule = (cSchedule*)Schedules->GetSchedule(channel, true);

         if (!EpgHandlers.BeginSegmentTransfer(channel))
            return "busy";

         const bool external = EpgHandlers.HandledExternally(channel);
         const bool update = external && EpgHandlers.IsUpdate(eventId, start, tableId, version);

         if (update)
         {
            cEvent event(eventId);
            uchar contents[MaxEventContents] = { (uchar)strtol(v[9].c_str(), NULL, 0) };

            event.SetStartTime(start);
            event.SetDuration(atoi(v[5].c_str()));
            event.SetTableID(tableId);
            event.SetVersion(version);

            // as cEIT: NULL if the broadcaster doesn't send the text

            EpgHandlers.SetTitle(&event, v[6].c_str());
            EpgHandlers.SetShortText(&event, v[7].empty() ? NULL : v[7].c_str());
            EpgHandlers.SetDescription(&event, v[8].empty() ? NULL : v[8].c_str());
            EpgHandlers.SetContents(&event, contents);
            EpgHandlers.HandleEvent(&event);
         }

         EpgHandlers.DropOutdated(schedule, start, start + 1, tableId, version);
         EpgHandlers.EndSegmentTransfer(true);
         replyCode = 900;

         return !external ? "not handled externally" : update ? "stored" : "no update";
      }
};

VDRPLUGINCREATOR(cPluginRulestest);
