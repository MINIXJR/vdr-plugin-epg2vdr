/*
 * deviceinfo.h: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#pragma once

#include <map>
#include <set>
#include <string>
#include <utility>

#include <vdr/thread.h>
#include <vdr/tools.h>

#include "lib/common.h"
#include "lib/db.h"

class cChannel;
class cDevice;

//***************************************************************************
// Device Info
//  - publish the receiving devices of this VDR and the channels they can
//    receive (tables vdrdevices and vdrchannels), epgd can't know it.
//  - the devices are asked for their abilities, independent of the kind of
//    reception (satellite, cable, terrestrial, devices of other plugins)
//***************************************************************************

class cDeviceInfo
{
   public:

      // the setup may only be read by VDRs main thread

      void takeSetup();

      int update(cDbConnection* connection, const char* uuid, const std::set<std::string>& channelIds);
      void close();           // before the connection is deleted

   private:

      struct Device
      {
         std::string name;
         std::string type;
         int bondGroup {0};

         bool operator == (const Device& o) const
         { return name == o.name && type == o.type && bondGroup == o.bondGroup; }
      };

      struct Reception
      {
         std::string transponder;
         std::string bondKey;

         bool operator == (const Reception& o) const
         { return transponder == o.transponder && bondKey == o.bondKey; }
      };

      typedef std::map<int, Device> Devices;                              // by device number
      typedef std::map<std::pair<std::string, int>, Reception> Receptions; // by channel id, device number

      int open(cDbConnection* connection);
      int collect(const std::set<std::string>& channelIds, Devices& devices, Receptions& receptions);
      int load(const char* uuid);
      int store(const char* uuid, const Devices& devices, const Receptions& receptions);

      static std::string typeOf(const cDevice* device);
      static std::string transponderOf(const cChannel* channel);
      static std::string bondKeyOf(const cDevice* device, const cChannel* channel, bool diseqc, int slof);

      cDbTable* deviceDb {};
      cDbTable* receptionDb {};
      cDbStatement* selectDevices {};
      cDbStatement* selectReceptions {};

      // content of the database, valid if loaded

      int loaded {no};
      Devices publishedDevices;
      Receptions publishedReceptions;

      // copy of the setup values

      cMutex setupMutex;
      bool setupTaken {false};
      std::string setupBondings;
      bool setupDiseqc {false};
      int setupSlof {0};
};
