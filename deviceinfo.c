/*
 * deviceinfo.c: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <vdr/channels.h>
#include <vdr/config.h>
#include <vdr/device.h>
#include <vdr/diseqc.h>
#include <vdr/dvbdevice.h>
#include <vdr/sources.h>

#include "lib/vdrlocks.h"
#include "deviceinfo.h"

//***************************************************************************
// Take Setup
//  - called by VDRs main thread, the setup menu replaces the strings there
//***************************************************************************

void cDeviceInfo::takeSetup()
{
   const char* bondings = notNull(*Setup.DeviceBondings, "");

   cMutexLock lock(&setupMutex);

   if (setupBondings != bondings)
      setupBondings = bondings;

   setupDiseqc = Setup.DiSEqC;
   setupSlof = Setup.LnbSLOF;
   setupTaken = true;
}

//***************************************************************************
// Open / Close
//***************************************************************************

int cDeviceInfo::open(cDbConnection* connection)
{
   if (deviceDb)
      return success;

   int status = success;

   deviceDb = new cDbTable(connection, "vdrdevices");
   receptionDb = new cDbTable(connection, "vdrchannels");

   for (cDbTable* table : { deviceDb, receptionDb })
   {
      if (status == success && table->open() != success)
         status = fail;
   }

   if (status == success)
   {
      // select device, name, type, bondgroup
      //   from vdrdevices where vdruuid = ?

      selectDevices = new cDbStatement(deviceDb);

      selectDevices->build("select ");
      selectDevices->bind("DEVICE", cDBS::bndOut);
      selectDevices->bind("NAME", cDBS::bndOut, ", ");
      selectDevices->bind("TYPE", cDBS::bndOut, ", ");
      selectDevices->bind("BONDGROUP", cDBS::bndOut, ", ");
      selectDevices->build(" from %s where ", deviceDb->TableName());
      selectDevices->bind("VDRUUID", cDBS::bndIn | cDBS::bndSet);

      status += selectDevices->prepare();

      // select channelid, device, transponder, bondkey
      //   from vdrchannels where vdruuid = ?

      selectReceptions = new cDbStatement(receptionDb);

      selectReceptions->build("select ");
      selectReceptions->bind("CHANNELID", cDBS::bndOut);
      selectReceptions->bind("DEVICE", cDBS::bndOut, ", ");
      selectReceptions->bind("TRANSPONDER", cDBS::bndOut, ", ");
      selectReceptions->bind("BONDKEY", cDBS::bndOut, ", ");
      selectReceptions->build(" from %s where ", receptionDb->TableName());
      selectReceptions->bind("VDRUUID", cDBS::bndIn | cDBS::bndSet);

      status += selectReceptions->prepare();
   }

   if (status != success)
      close();

   return status == success ? success : fail;
}

void cDeviceInfo::close()
{
   delete selectDevices;       selectDevices = 0;
   delete selectReceptions;    selectReceptions = 0;
   delete deviceDb;            deviceDb = 0;
   delete receptionDb;         receptionDb = 0;

   loaded = no;                // read again after (re)connect
}

//***************************************************************************
// Update
//  - the rows are kept if the VDR terminates, epgd needs them for
//    VDRs which are switched off as well
//***************************************************************************

int cDeviceInfo::update(cDbConnection* connection, const char* uuid, const std::set<std::string>& channelIds)
{
   Devices devices;
   Receptions receptions;

   if (collect(channelIds, devices, receptions) != success)
      return fail;

   if (open(connection) != success)
      return fail;

   if (!loaded && load(uuid) != success)
      return fail;

   if (devices == publishedDevices && receptions == publishedReceptions)
      return success;

   loaded = no;                // until the changes are stored

   if (store(uuid, devices, receptions) != success)
   {
      tell(0, "Error: Storing the receiving devices failed");
      return fail;
   }

   publishedDevices.swap(devices);
   publishedReceptions.swap(receptions);
   loaded = yes;

   tell(0, "Published %zu receiving devices with %zu channel assignments",
        publishedDevices.size(), publishedReceptions.size());

   return success;
}

//***************************************************************************
// Collect
//***************************************************************************

int cDeviceInfo::collect(const std::set<std::string>& channelIds, Devices& devices, Receptions& receptions)
{
   std::string bondings;
   bool diseqc;
   int slof;

   {
      cMutexLock lock(&setupMutex);

      if (!setupTaken)
         return fail;          // retry later

      bondings = setupBondings;
      diseqc = setupDiseqc;
      slof = setupSlof;
   }

   // the devices, without those which can't receive (output devices)

   for (int i = 0; i < cDevice::NumDevices(); i++)
   {
      const cDevice* device = cDevice::GetDevice(i);

      if (!device || !device->NumProvidedSystems())
         continue;

      Device d;

      d.name = std::string(notNull(*device->DeviceName(), "")).substr(0, 100);
      d.type = typeOf(device).substr(0, 50);

      devices[i + 1] = d;
   }

   // the bonded devices, like cDvbDevice::BondDevices()
   //  - a single device at a cable isn't bonded
   //  - VDR only bonds DVB devices and stops at the first error

   cSatCableNumbers cables(MAXDEVICES, bondings.c_str());

   for (int i = 0; i < cDevice::NumDevices(); i++)
   {
      int first = cables.FirstDeviceIndex(i);

      if (first < 0)
         continue;

      if (!dynamic_cast<const cDvbDevice*>(cDevice::GetDevice(i)) ||
          !dynamic_cast<const cDvbDevice*>(cDevice::GetDevice(first)))
         break;

      for (int n : { first, i })
      {
         auto d = devices.find(n + 1);

         if (d != devices.end())
            d->second.bondGroup = cables.Array()[i];
      }
   }

   // the channels
   //  - the CAM isn't considered, its state changes at runtime

   GET_CHANNELS_READ(channels);

   if (!channels)
      return fail;

   for (const cChannel* channel = channels->First(); channel; channel = channels->Next(channel))
   {
      if (channel->GroupSep())
         continue;

      std::string id = *channel->GetChannelID().ToString();

      if (!channelIds.count(id))
         continue;

      for (const auto& d : devices)
      {
         const cDevice* device = cDevice::GetDevice(d.first - 1);

         // a specific device is requested by the channel

         if (channel->Ca() && channel->Ca() <= CA_DVB_MAX && channel->Ca() != d.first)
            continue;

         if (!device || !device->ProvidesTransponder(channel))
            continue;

         Reception r;

         r.transponder = transponderOf(channel);

         if (d.second.bondGroup)
            r.bondKey = bondKeyOf(device, channel, diseqc, slof);

         receptions[std::make_pair(id, d.first)] = r;
      }
   }

   return success;
}

//***************************************************************************
// Type Of
//  - the kinds of reception a device supports, DeviceType() of a DVB device
//    is unknown ('???') until it was tuned the first time
//***************************************************************************

std::string cDeviceInfo::typeOf(const cDevice* device)
{
   static const struct { int source; const char* name; } sources[] =
   {
      { cSource::stSat,   "DVB-S" },
      { cSource::stCable, "DVB-C" },
      { cSource::stTerr,  "DVB-T" },
      { cSource::stAtsc,  "ATSC" }
   };

   std::string type;

   for (const auto& s : sources)
   {
      if (device->ProvidesSource(s.source))
         type += (type.empty() ? "" : ", ") + std::string(s.name);
   }

   return !type.empty() ? type : notNull(*device->DeviceType(), "");
}

//***************************************************************************
// Transponder Of
//  - same criteria as cDvbTuner::IsTunedTo(), channels which differ in one
//    of them are received by separate devices.
//  - sources of plugins (e.g. IPTV) don't have transponders, there each
//    channel needs its own device
//***************************************************************************

std::string cDeviceInfo::transponderOf(const cChannel* channel)
{
   int source = channel->Source();

   if (!cSource::IsSat(source) && !cSource::IsCable(source) &&
       !cSource::IsTerr(source) && !cSource::IsAtsc(source))
      return *channel->GetChannelID().ToString();

   std::string transponder = *cString::sprintf("%s-%d-%d-%s", *cSource::ToString(source),
                                               channel->Transponder(), channel->Srate(), channel->Parameters());

   return transponder.substr(0, 150);
}

//***************************************************************************
// Bond Key Of
//  - same criteria as cDvbTuner::GetBondingParams()
//***************************************************************************

std::string cDeviceInfo::bondKeyOf(const cDevice* device, const cChannel* channel, bool diseqc, int slof)
{
   cDvbTransponderParameters dtp(channel->Parameters());

   if (diseqc)
   {
      const cDiseqc* d = Diseqcs.Get(device->DeviceNumber() + 1, channel->Source(),
                                     channel->Frequency(), dtp.Polarization(), NULL);

      return d ? std::string(notNull(d->Commands(), "")).substr(0, 200) : "";
   }

   bool low = channel->Frequency() < slof;
   bool volt13 = dtp.Polarization() == 'V' || dtp.Polarization() == 'R';

   return std::string(volt13 ? "13V" : "18V") + (low ? "/low" : "/high");
}

//***************************************************************************
// Load
//***************************************************************************

int cDeviceInfo::load(const char* uuid)
{
   publishedDevices.clear();
   publishedReceptions.clear();

   deviceDb->clear();
   deviceDb->setValue("VDRUUID", uuid);

   int f = selectDevices->find();

   if (f == fail)
      return fail;

   for (; f; f = selectDevices->fetch())
   {
      Device& d = publishedDevices[deviceDb->getIntValue("DEVICE")];

      d.name = notNull(deviceDb->getStrValue("NAME"), "");
      d.type = notNull(deviceDb->getStrValue("TYPE"), "");
      d.bondGroup = deviceDb->getIntValue("BONDGROUP");
   }

   selectDevices->freeResult();

   receptionDb->clear();
   receptionDb->setValue("VDRUUID", uuid);

   if ((f = selectReceptions->find()) == fail)
      return fail;

   for (; f; f = selectReceptions->fetch())
   {
      Reception& r = publishedReceptions[std::make_pair(std::string(receptionDb->getStrValue("CHANNELID")),
                                                        (int)receptionDb->getIntValue("DEVICE"))];

      r.transponder = notNull(receptionDb->getStrValue("TRANSPONDER"), "");
      r.bondKey = notNull(receptionDb->getStrValue("BONDKEY"), "");
   }

   selectReceptions->freeResult();

   loaded = yes;

   return success;
}

//***************************************************************************
// Store
//  - only the differences, all or nothing
//***************************************************************************

int cDeviceInfo::store(const char* uuid, const Devices& devices, const Receptions& receptions)
{
   cDbConnection* connection = deviceDb->getConnection();
   int status = connection->startTransaction();

   for (const auto& d : publishedDevices)
   {
      if (status == success && !devices.count(d.first))
         status = deviceDb->deleteWhere("vdruuid = '%s' and device = %d", uuid, d.first);
   }

   for (const auto& r : publishedReceptions)
   {
      if (status == success && !receptions.count(r.first))
         status = receptionDb->deleteWhere("vdruuid = '%s' and channelid = '%s' and device = %d",
                                           uuid, r.first.first.c_str(), r.first.second);
   }

   for (const auto& d : devices)
   {
      auto it = publishedDevices.find(d.first);

      if (status != success || (it != publishedDevices.end() && it->second == d.second))
         continue;

      deviceDb->clear();
      deviceDb->setValue("VDRUUID", uuid);
      deviceDb->setValue("DEVICE", d.first);
      deviceDb->setValue("NAME", d.second.name.c_str());
      deviceDb->setValue("TYPE", d.second.type.c_str());
      deviceDb->setValue("BONDGROUP", d.second.bondGroup);

      status = it == publishedDevices.end() ? deviceDb->insert() : deviceDb->update();
   }

   for (const auto& r : receptions)
   {
      auto it = publishedReceptions.find(r.first);

      if (status != success || (it != publishedReceptions.end() && it->second == r.second))
         continue;

      receptionDb->clear();
      receptionDb->setValue("VDRUUID", uuid);
      receptionDb->setValue("CHANNELID", r.first.first.c_str());
      receptionDb->setValue("DEVICE", r.first.second);
      receptionDb->setValue("TRANSPONDER", r.second.transponder.c_str());

      if (!r.second.bondKey.empty())
         receptionDb->setValue("BONDKEY", r.second.bondKey.c_str());

      status = it == publishedReceptions.end() ? receptionDb->insert() : receptionDb->update();
   }

   if (status != success)
   {
      connection->rollback();
      return fail;
   }

   return connection->commit();
}
