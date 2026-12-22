/*
 * plgconfig.h:
 *
 * See the README file for copyright information and how to reach the author.
 *
 * $Id: config.h,v 1.2 2012/10/26 08:44:13 wendel Exp $
 */

#pragma once

#include "lib/config.h"

//***************************************************************************
// Config
//***************************************************************************

struct cEpg2VdrConfig : public cEpgConfig
{
   public:

      enum CommonRecFolder
      {
         crfNone,     // all recordings are only available for this VDR
         crfAll,      // the whole video directory is shared with the other VDRs
         crfAuto      // the network drives are shared, detected by cRecordingStorages
      };

      cEpg2VdrConfig() : cEpgConfig() {};

      int mainmenuVisible {true};
      int mainmenuFullupdate {0};
      int activeOnEpgd {false};
      int scheduleBoot {false};
      int blacklist {false};            // to enable noepg feature
      int masterMode {0};
      int shareInWeb {true};            // 'am verbund teilnehmen'
      int createTimerLocal {false};
      int useCommonRecFolder {crfAll};  // NAS, see CommonRecFolder
      int keepLiveTuner {no};           // the timer conflict check of epgd keeps a tuner free for live TV
      int conflictCheckInterval {30};   // minutes between two checks of the timer conflicts, 0 -> off
      int conflictNotWhileReplaying {no};
      int missingStorageDays {30};      // keep the recordings of a missing storage at the database, 0 -> without limit
      int xchgOkBlue {false};

      int replaceScheduleMenu {false};
      int replaceTimerMenu {false};
      int userIndex {0};
      char user[100+TB] {};
      int showEmptyChannels {false};
      int extendedEpgData2Aux {false};
      int switchTimerNotifyTime {0};
      int closeOnSwith {false};
};

extern cEpg2VdrConfig Epg2VdrConfig;
