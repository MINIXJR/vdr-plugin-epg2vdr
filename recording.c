/*
 * recording.c: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <algorithm>
#include <set>
#include <dirent.h>
#include <vector>

#include <vdr/videodir.h>

#include "lib/common.h"
#include "update.h"
#include "recerrors.h"

//***************************************************************************
// Is Protected
//***************************************************************************

int isProtected(const char* path)
{
   char* dir;
   int fsk = no;
   char* file = 0;
   char* p = 0;

   const char* videoDir = cVideoDirectory::Name();

   if (strncmp(path, videoDir, strlen(videoDir)) != 0)
   {
      tell(0, "Fatal: Unexpected video dir in '%s'", path);
      return no;
   }

   dir = strdup(path + strlen(videoDir));

   do
   {
      if (p) *p = 0;

      asprintf(&file, "%s/%s/protection.fsk", videoDir, dir);
      fsk = fileExists(file);
      free(file);

   } while (!fsk && (p = strrchr(dir, '/')));

   tell(3, "'%s' is %sprotected", path, fsk ? "" : "not ");
   free(dir);

   return fsk;
}

//***************************************************************************
// Cleanup Deleted Recordings from Table
//***************************************************************************

//***************************************************************************
// Recordings Scan Active
//   VDR reads the video directory by the thread 'video directory scanner',
//   as long as it is running (e.g. at startup) the recordings list is incomplete!
//   The kernel truncates the thread name to 15 characters -> 'video directory'
//***************************************************************************

bool cUpdate::recordingsScanActive()
{
   DIR* dir = opendir("/proc/self/task");

   if (!dir)
      return false;

   bool active {false};

   while (dirent* entry = readdir(dir))
   {
      if (entry->d_name[0] == '.')
         continue;

      char comm[100] {};
      std::string path = std::string("/proc/self/task/") + entry->d_name + "/comm";
      FILE* fp = fopen(path.c_str(), "r");

      if (!fp)
         continue;

      if (fgets(comm, sizeof(comm), fp) && strncmp(comm, "video directory", 15) == 0)
         active = true;

      fclose(fp);

      if (active)
         break;
   }

   closedir(dir);

   return active;
}

//***************************************************************************
// Recording List Lock
//***************************************************************************

cUpdate::cRecordingListLock::cRecordingListLock(cDbConnection* aConnection, bool aNeeded)
   : connection(aConnection), needed(aNeeded)
{
   int result {0};

   locked = !needed
      || (connection->query(result, "select ifnull(get_lock(concat(database(), '.recordinglist'), 2), 0)") == success && result);

   if (!locked)
      tell(1, "Info: Recording list is just updated by an other VDR, trying again later");
}

cUpdate::cRecordingListLock::~cRecordingListLock()
{
   int result {0};

   if (needed && locked && connection->isConnected())
      connection->query(result, "select ifnull(release_lock(concat(database(), '.recordinglist')), 0)");
}

//***************************************************************************
// Recording Owner
//  - empty for the recordings of a common folder
//***************************************************************************

const char* cUpdate::recordingOwner(cRecordingStorages::Share::Kind kind) const
{
   if (commonFoldersAuto())
      return kind == cRecordingStorages::Share::kCommon ? "" : Epg2VdrConfig.uuid;

   return Epg2VdrConfig.useCommonRecFolder ? "" : Epg2VdrConfig.uuid;
}

//***************************************************************************
// Recording Refs
//***************************************************************************

std::vector<cRecordingStorages::Share::Other> cUpdate::recordingRefs(const std::string& path) const
{
   if (!commonFoldersAuto())
      return { { recordingOwner(cRecordingStorages::Share::kPrivate), path } };

   std::vector<cRecordingStorages::Share::Other> refs;
   const cRecordingStorages::Share share = recordingStorages.shareOf(path);

   for (const auto& other : share.others)
   {
      refs.push_back(other);
      refs.push_back({ "", other.path });
   }

   if (share.kind == cRecordingStorages::Share::kPrivate)
      refs.push_back({ Epg2VdrConfig.uuid, path });

   refs.push_back({ "", path });

   if (share.kind != cRecordingStorages::Share::kPrivate)
      refs.push_back({ Epg2VdrConfig.uuid, path });

   return refs;
}

//***************************************************************************
// Select Recording Keys
//***************************************************************************

static std::string recordingKey(const char* md5path, time_t start)
{
   return std::string(md5path) + "/" + std::to_string(start);
}

int cUpdate::selectRecordingKeys(std::set<std::string>& privateKeys, std::set<std::string>& commonKeys)
{
   MYSQL_RES* res {};

   if (connection->query("select md5path, starttime, owner from %s where vdruuid = '%s' and (state <> 'D' or state is null)",
                         recordingListDb->TableName(), Epg2VdrConfig.uuid) != success
       || !(res = mysql_store_result(connection->getMySql())))
      return fail;

   while (MYSQL_ROW row = mysql_fetch_row(res))
      (isEmpty(row[2]) ? commonKeys : privateKeys).insert(recordingKey(row[0], atol(row[1])));

   mysql_free_result(res);

   return success;
}

//***************************************************************************
// Change Recording Owner
//  - part of the primary key, an already existing row of the new owner wins
//***************************************************************************

int cUpdate::changeRecordingOwner(const char* md5path, time_t start, const char* from, const char* to)
{
   if (connection->query("update ignore %s set owner = '%s' where md5path = '%s' and starttime = %ld and owner = '%s'",
                         recordingListDb->TableName(), to, md5path, (long)start, from) != success)
      return fail;

   return recordingListDb->deleteWhere("md5path = '%s' and starttime = %ld and owner = '%s'", md5path, (long)start, from);
}

//***************************************************************************
// Is Listed By Other
//  - recording at the video directory of an other VDR, available at the
//    database by this one?
//***************************************************************************

bool cUpdate::isListedByOther(const cRecordingStorages::Share& share, const char* path, time_t start)
{
   for (const auto& other : share.others)
   {
      md5Buf md5path;

      createMd5(other.path.c_str(), md5path);

      for (const char* owner : { other.uuid.c_str(), "" })
      {
         recordingListDb->clear();
         recordingListDb->setValue("MD5PATH", md5path);
         recordingListDb->setValue("STARTTIME", start);
         recordingListDb->setValue("OWNER", owner);

         // with the same path it may be our own row (option changed), this doesn't count

         bool found = recordingListDb->find() && !recordingListDb->hasValue("STATE", "D")
            && (other.path != path || !recordingListDb->hasValue("VDRUUID", Epg2VdrConfig.uuid));

         recordingListDb->reset();

         if (found)
            return true;
      }
   }

   return false;
}

//***************************************************************************
// Cleanup Deleted Recordings
//***************************************************************************

int cUpdate::cleanupDeletedRecordings(int force)
{
   int delCnt = 0;
   md5Buf md5path;
   std::set<std::string> recMd5List;
   std::set<std::string> recPaths;
   int keptCnt = 0;
   int recordingCount = 0;

   // don't check against an incomplete recordings list,
   //   all recordings not read yet would be marked as deleted

   if (recordingsScanActive())
   {
      tell(1, "Video directory scan in progress, cleanup of deleted recordings postponed");
      return fail;
   }

   // --------------------------
   // create set of existing recordings (to improve speed),
   //   lock the recordings only for this, not during the database access

   {
#if defined (APIVERSNUM) && (APIVERSNUM >= 20301)
      LOCK_RECORDINGS_READ;
      const cRecordings* recordings = Recordings;
#else
      const cRecordings* recordings = &Recordings;
#endif

      recordingCount = recordings->Count();

      if (recordingCount == lastRecordingCount && !force && !recordingStorages.isCheckDue())
         return done;

      tell(0, "Cleanup deleted recordings at database%s", force ? " (forced)" : "");

      for (const cRecording* rec = recordings->First(); rec; rec = recordings->Next(rec))
      {
         int pathOffset = 0;

         if (strncmp(rec->FileName(), videoBasePath, strlen(videoBasePath)) == 0)
         {
            pathOffset = strlen(videoBasePath);

            if (*(rec->FileName()+pathOffset) == '/')
               pathOffset++;
         }

         createMd5(rec->FileName()+pathOffset, md5path);

         tell(5, "DEBUG: Recording: '%s' [%s]", rec->Title(), rec->FileName());
         recMd5List.insert(md5path);
         recPaths.insert(rec->FileName()+pathOffset);
      }
   }  // release recordings lock

   // recordings of a storage which isn't available now (NAS, ...) are not deleted

   if (recordingStorages.begin(connection, Epg2VdrConfig.uuid, videoBasePath, recPaths,
                               Epg2VdrConfig.missingStorageDays, Epg2VdrConfig.useCommonRecFolder) != success)
   {
      tell(0, "Error: Can't check the recording storages, cleanup of deleted recordings postponed");
      return fail;
   }

   // not before the access to the storages, it may block if a network drive is gone

   cRecordingListLock lock(connection, commonFoldersAuto());

   if (!lock.isLocked())
      return fail;

   // additional recordings, e.g. of a storage which is available again -> update the table

   if (!force && recordingCount > lastRecordingCount)
      recordingStateChangedTrigger = yes;

   keptFolders.clear();

   connection->startTransaction();

   recordingListDb->clear();
   recordingListDb->setValue("VDRUUID", Epg2VdrConfig.uuid);

   for (int f = selectRecordings->find(); f && dbConnected() && !stopping(); f = selectRecordings->fetch())
   {
      // bin 'ich' zuständig?

      if (!recordingListDb->hasValue("VDRUUID", Epg2VdrConfig.uuid))
      {
         if (!recordingListDb->hasValue("OWNER", "") || !Epg2VdrConfig.useCommonRecFolder)
            continue;

         if (commonFoldersAuto())
         {
            // only the common folders this VDR has access to

            const std::string path = recordingListDb->getStrValue("PATH");

            if (recordingStorages.shareOf(path).kind != cRecordingStorages::Share::kCommon
                || !recordingStorages.isSameLocation(path, recordingListDb->getStrValue("VDRUUID")))
               continue;
         }

         // sonderlocke, das mounted ggf. nicht jeder überall

         else if (recordingListDb->getIntValue("FSK"))
            continue;

         // the folder of a VDR which detects them automatically may be unknown here

         else if (recordingStorages.isAutoVdr(recordingListDb->getStrValue("VDRUUID"))
                  && !recordingStorages.isSameLocation(recordingListDb->getStrValue("PATH"),
                                                       recordingListDb->getStrValue("VDRUUID")))
            continue;
      }

      if (recMd5List.find(recordingListDb->getStrValue("MD5PATH")) == recMd5List.end())
      {
         if (recordingStorages.keep(notNull(recordingListDb->getStrValue("PATH"), ""),
                                    recordingListDb->hasValue("VDRUUID", Epg2VdrConfig.uuid)))
         {
            keptCnt++;

            if (!recordingListDb->getValue("FOLDER")->isEmpty())
               keptFolders.insert(recordingListDb->getStrValue("FOLDER"));

            continue;
         }

         // not found, mark as deleted

         delCnt++;
         recordingListDb->setValue("STATE", "D");
         recordingListDb->update();
      }
   }

   selectRecordings->freeResult();

   if (!stopping() && recordingStorages.end() != success)
   {
      connection->rollback();
      tell(0, "Error: Can't store the recording storages, cleanup of deleted recordings postponed");
      return fail;
   }

   connection->commit();

   if (stopping())
   {
      tell(0, "Info: Cleanup of deleted recordings aborted, thread stopping (%d marked)", delCnt);
      return fail;
   }

   lastRecordingCount = recordingCount;

   tell(0, "Info: Marked %d recordings as deleted, kept %d not known by VDR", delCnt, keptCnt);

   return success;
}

//***************************************************************************
// Update Pending Recording Info Files
//***************************************************************************

int cUpdate::updatePendingRecordingInfoFiles()
{
   cEventDetails evd;
   int count = 0;
   std::vector<std::pair<std::string,tEventID>> pending;   // path, event id

   // take the pending recordings, the queue is filled by the status interface in an other thread

   std::queue<std::string> newRecordings;

   {
      cMutexLock lock(&pendingRecMutex);
      std::swap(newRecordings, pendingNewRecordings);
   }

   if (newRecordings.empty())
      return done;

   tell(1, "Updating recording info in info.epg2vdr");

   // lookup the pending recordings, lock only for the lookup

   {
#if defined (APIVERSNUM) && (APIVERSNUM >= 20301)
      LOCK_RECORDINGS_READ;
      const cRecordings* recordings = Recordings;
#else
      const cRecordings* recordings = &Recordings;
#endif

      while (!newRecordings.empty())
      {
         std::string path = newRecordings.front();
         const cRecording* rec = ((cRecordings*)recordings)->GetByName(path.c_str());

         newRecordings.pop();

         if (!rec || !rec->Info() || !rec->Info()->GetEvent())
         {
            tell(0, "Warning: Recording '%s' not found or missin recording info,"
                 " can't create info.epg2vdr", path.c_str());
            continue;
         }

         pending.push_back(std::make_pair(path, rec->Info()->GetEvent()->EventID()));
      }
   }

   // iterate over pending recordings, without holding a VDR lock

   for (const auto& p : pending)
   {
      const std::string& path = p.first;
      tEventID eventId = p.second;

      useeventsDb->clear();
      useeventsDb->setValue("USEID", (int)eventId);

      if (selectEventById->find())
      {
         evd.loadFromFs(path.c_str(), useeventsDb->getRow());
         evd.updateByRow(useeventsDb->getRow());

         if (evd.getChanges())
         {
            count++;
            evd.storeToFs(path.c_str());

            tell(1, "Updated/Created recording info for %d in info.epg2vdr with %d changes",
                 eventId, evd.getChanges());
         }
      }
      else
         tell(0, "Warning: Event %d not found in table", eventId);

      selectEventById->freeResult();
   }

   tell(1, "Updated %d pending info.epg2vdr files", count);

   return done;
}

//***************************************************************************
// Store All Recording Info Files (only used by manual trigger)
//***************************************************************************

int cUpdate::storeAllRecordingInfoFiles()
{
   cEventDetails evd;
   int count = 0;
   int imgCount = 0;

   tell(1, "Store info.epg2vdr for all recordings");

   connection->startTransaction();
   recordingListDb->clear();
   recordingListDb->setValue("VDRUUID", Epg2VdrConfig.uuid);

   for (int f = selectRecordings->find(); f && dbConnected() && !stopping(); f = selectRecordings->fetch())
   {
      char* path;

      // bin 'ich' zuständig?

      if (!recordingListDb->hasValue("VDRUUID", Epg2VdrConfig.uuid))
      {
         // nicht zuständig wenn OWNER nicht leer oder ich nicht am NAS Verbund teilnehme

         if (!recordingListDb->hasValue("OWNER", "") || !Epg2VdrConfig.useCommonRecFolder || commonFoldersAuto())
            continue;
      }

      asprintf(&path, "%s/%s", videoBasePath, recordingListDb->getStrValue("PATH"));

      evd.loadFromFs(path, recordingListDb->getRow());
      evd.updateByRow(recordingListDb->getRow());

      if (evd.getChanges())
      {
         count++;
         evd.storeToFs(path);

         tell(2, "Store recording info for %ld in info.epg2vdr with %d changes",
              recordingListDb->getIntValue("EVENTID"), evd.getChanges());
      }

      time_t sp = time(0);
      recordingListDb->setValue("LASTIFOUPD", sp);
      recordingListDb->update(sp);

      // store the pictures to the filesystem

      // recordingImagesDb->clear();
      // recordingImagesDb->setValue("IMGID", recordingListDb->getStrValue("IMGID"));

      // for (int i = selectImagesOfRecording->find(); i && dbConnected(); i = selectImagesOfRecording->fetch())
      // {
      //    char* imgPath {};
      //    int lfn = recordingImagesDb->getIntValue("LFN");
      //    int size = imageSize.getIntValue();

      //    asprintf(&imgPath, "%s/epg2vdr_%d.jpg", path, lfn);

      //    if (!fileExists(imgPath) || fileSize(imgPath) != size)
      //    {
      //       tell(1, "Storing image of recording '%s'  to '%s'", recordingListDb->getStrValue("TITLE"), imgPath);

      //       if (fileExists(imgPath))
      //          removeFile(imgPath);

      //       storeToFile(imgPath, recordingImagesDb->getStrValue("IMAGE"), size);
      //       imgCount++;
      //    }

      //    free(imgPath);
      // }

      // selectImagesOfRecording->freeResult();

      free(path);
   }

   connection->commit();
   selectRecordings->freeResult();
   storeAllRecordingInfoFilesTrigger = no;

   tell(1, "Stored %d info.epg2vdr files and %d images", count, imgCount);

   return done;
}

//***************************************************************************
// Update Recording Info Files
//***************************************************************************

int cUpdate::updateRecordingInfoFiles()
{
   cEventDetails evd;
   int count = 0;

   tell(1, "Update info.epg2vdr recordings");

   connection->startTransaction();
   recordingListDb->clear();

   for (int f = selectRecForInfoUpdate->find(); f && dbConnected() && !stopping(); f = selectRecForInfoUpdate->fetch())
   {
      char* path;

      // the one which cares about the common recording does it

      if (commonFoldersAuto() && recordingListDb->hasValue("OWNER", "")
          && !recordingListDb->hasValue("VDRUUID", Epg2VdrConfig.uuid))
         continue;

      asprintf(&path, "%s/%s", videoBasePath, recordingListDb->getStrValue("PATH"));

      // only update if this VDR can access the recording folder ...

      if (folderExists(path))
      {
         evd.loadFromFs(path, recordingListDb->getRow());
         evd.updateByRow(recordingListDb->getRow());

         if (evd.getChanges())
         {
            count++;
            evd.storeToFs(path);

            tell(1, "Update recording info for %ld in info.epg2vdr with %d changes",
                 recordingListDb->getIntValue("EVENTID"), evd.getChanges());
         }

         time_t sp = time(0);
         recordingListDb->setValue("LASTIFOUPD", sp);
         recordingListDb->update(sp);                     // force same stamp!
      }
      else
      {
         tell(3, "Info: Folder '%s' not found, suppose it belong to another vdr", path);
      }

      free(path);
   }

   connection->commit();
   selectRecForInfoUpdate->freeResult();
   tell(1, "Updated %d info.epg2vdr files", count);

   return done;
}

//***************************************************************************
// Update Recording Table
//***************************************************************************

int cUpdate::updateRecordingTable(int fullReload)
{
   int count = 0, insCnt = 0, updCnt = 0, dirCnt = 0, otherCnt = 0, missCnt = 0;
   std::set<std::string> privateKeys;          // own rows which may have to be converted
   std::set<std::string> commonKeys;

   struct RecInfo
   {
      std::string name;
      int hierarchyLevels {0};
      std::string fileName;
      std::string baseName;
      std::string folder;
      time_t start {0};
      int inUse {0};
      int length {0};
      std::string title;
      std::string subTitle;
      std::string description;
      std::string longdescription;
      std::string channelId;
      std::string channelName;
      int hasChannel {no};
      int eventId {0};
      int errors {na};
      int doneId {0};
      int fsk {no};
      int exists {yes};
   };

   std::vector<RecInfo> recInfos;

   // first cleanup, at least to adjust count in 'lastRecordingCount' and to detect
   //   the folders we have to keep
   //   (on full reload the rows are removed below, within the transaction)

   if (fullReload)
      keptFolders.clear();
   else if (cleanupDeletedRecordings(yes) != success)
      return fail;

   // ----------------
   // snapshot of the recordings, the VDR lists are locked only while copying
   //   (read lock is sufficient, sequence: Channels -> Recordings -> Schedules)

   {
#if defined (APIVERSNUM) && (APIVERSNUM >= 20301)
      LOCK_CHANNELS_READ;
      const cChannels* channels = Channels;
      LOCK_RECORDINGS_READ;
      const cRecordings* recordings = Recordings;
#else
      cChannels* channels = &Channels;
      const cRecordings* recordings = &Recordings;
#endif

#if (defined (APIVERSNUM) && (APIVERSNUM >= 20304))
      cStateKey schedulesKey;
      const cSchedules* schedules = cSchedules::GetSchedulesRead(schedulesKey, 500/*ms*/);
#endif

      for (const cRecording* rec = recordings->First(); rec; rec = recordings->Next(rec))
      {
         RecInfo ri;
         const cRecordingInfo* recInfo = rec->Info();

         ri.name = notNull(rec->Name(), "");
         ri.hierarchyLevels = rec->HierarchyLevels();
         ri.fileName = rec->FileName();
         ri.baseName = notNull(rec->BaseName(), "");
         ri.folder = notNull(rec->Folder(), "");
         ri.start = rec->Start();
         ri.inUse = rec->IsInUse();
         ri.length = rec->LengthInSeconds() > 0 ? rec->LengthInSeconds() : 0;
         ri.title = ri.name;

         if (recInfo)
         {
            ri.channelId = *(recInfo->ChannelID().ToString());
            ri.subTitle = notNull(recInfo->ShortText(), "");
            ri.description = notNull(recInfo->Description(), "");

            if (const cChannel* channel = channels->GetByChannelID(recInfo->ChannelID()))
            {
               ri.hasChannel = yes;
               ri.channelName = notNull(channel->Name(), "");
            }

            if (recInfo->Title())
               ri.title = recInfo->Title();

            ri.errors = recordingErrorsOf(recInfo);
            ri.doneId = doneIdOf(recInfo);

            if (recInfo->GetEvent())
            {
               ri.eventId = recInfo->GetEvent()->EventID();

#if (defined (APIVERSNUM) && (APIVERSNUM >= 20304))
               const cChannel* channel = channels->GetByChannelID(recInfo->ChannelID());

               if (channel && schedules)
               {
                  cXml xml;
                  const cSchedule* s = (cSchedule*)schedules->GetSchedule(channel);

#if (defined (APIVERSNUM) && (APIVERSNUM >= 20501))
                  const cEvent* event = s ? s->GetEventById(ri.eventId) : 0;
#else
                  const cEvent* event = s ? s->GetEvent(ri.eventId) : 0;
#endif

                  if (event && !isEmpty(event->Aux()) && xml.set(event->Aux()) == success)
                  {
                     if (XMLElement* element = xml.getElementByName("longdescription"))
                        if (!isEmpty(element->GetText()))
                           ri.longdescription = element->GetText();
                  }
               }
#endif
            }
         }

         recInfos.push_back(ri);
      }

#if (defined (APIVERSNUM) && (APIVERSNUM >= 20304))
      if (schedules)
         schedulesKey.Remove();
#endif
   }

   // don't start if VDR is stopping

   if (stopping())
      return fail;

   // look for the recordings before the recording list gets locked for the other VDRs,
   //   the access may block if a network drive is gone

   if (commonFoldersAuto())
   {
      for (auto& ri : recInfos)
      {
         if (stopping())
            return fail;

         ri.exists = folderExists(ri.fileName.c_str());
         ri.fsk = ri.exists && isProtected(ri.fileName.c_str());
      }
   }

   // common rows are also used by VDRs which detect the folders automatically

   const bool keepCommon = fullReload && recordingStorages.hasAutoVdrs();
   cRecordingListLock lock(connection, commonFoldersAuto() || keepCommon);

   if (!lock.isLocked())
      return fail;

   // ----------------
   // update the database, without holding a VDR lock

   tell(0, "Updating recording list table");

   connection->startTransaction();

   if (fullReload)
      recordingListDb->deleteWhere("vdruuid = '%s'%s", Epg2VdrConfig.uuid, keepCommon ? " and owner <> ''" : "");

   if (commonFoldersAuto() && selectRecordingKeys(privateKeys, commonKeys) != success)
   {
      connection->rollback();
      tell(0, "Error: Can't select the recordings of this VDR, trying again later");
      return fail;
   }

   recordingDirDb->deleteWhere("vdruuid = '%s'", Epg2VdrConfig.uuid);

   // directories of the recordings only known by the database

   for (const auto& folder : keptFolders)
      dirCnt += updateRecordingDirectory((folder + "~").c_str(), std::count(folder.begin(), folder.end(), '~') + 1);

   for (const auto& ri : recInfos)
   {
      int insert;
      int fsk;
      md5Buf md5path;
      const char* title = ri.title.c_str();
      const char* subTitle = ri.subTitle.c_str();
      int pathOffset = 0;
      int baseChanges = 0;

      if (!dbConnected())
         break;                   // handled below

      if (stopping())
      {
         // VDR is stopping, end here instead of being cancelled by cThread::Cancel(),
         //   the caller keeps the trigger -> table gets updated on the next run.
         //   Rollback, don't leave the incomplete directories (and recordings) as long as VDR is off

         connection->rollback();
         tell(0, "Info: Recording table update aborted, thread stopping (%d recordings processed)", count);
         return fail;
      }

      // check if directory is registered

      if (ri.hierarchyLevels > 0)
         dirCnt += updateRecordingDirectory(ri.name.c_str(), ri.hierarchyLevels);

      // deleted or moved by an other VDR and this one hasn't read the directory again yet,
      //   or the network drive isn't available -> leave the row as it is

      if (!ri.exists)
      {
         missCnt++;
         continue;
      }

      // check if recording is registered

      if (strncmp(ri.fileName.c_str(), videoBasePath, strlen(videoBasePath)) == 0)
      {
         pathOffset = strlen(videoBasePath);

         if (ri.fileName.c_str()[pathOffset] == '/')
            pathOffset++;
      }

      createMd5(ri.fileName.c_str()+pathOffset, md5path);

      cRecordingStorages::Share share;

      if (commonFoldersAuto())
         share = recordingStorages.shareOf(ri.fileName.c_str()+pathOffset);

      const std::string key = recordingKey(md5path, ri.start);
      const bool common = share.kind == cRecordingStorages::Share::kCommon;
      const char* owner = recordingOwner(share.kind);

      // at the video directory of an other VDR and already listed by this one

      if (share.kind == cRecordingStorages::Share::kOther && isListedByOther(share, ri.fileName.c_str()+pathOffset, ri.start))
      {
         if (privateKeys.count(key) || commonKeys.count(key))
            recordingListDb->deleteWhere("md5path = '%s' and starttime = %ld and vdruuid = '%s'",
                                         md5path, (long)ri.start, Epg2VdrConfig.uuid);
         otherCnt++;
         continue;
      }

      // the network drive became available right now, the next update cares about it

      if (share.kind == cRecordingStorages::Share::kMissing && commonKeys.count(key))
      {
         otherCnt++;
         continue;
      }

      // convert the row if the kind of the storage has changed

      int converted {success};

      if (common && privateKeys.count(key))
         converted = changeRecordingOwner(md5path, ri.start, Epg2VdrConfig.uuid, "");
      else if (commonFoldersAuto() && !common && commonKeys.count(key))
         converted = changeRecordingOwner(md5path, ri.start, "", Epg2VdrConfig.uuid);

      if (converted != success)
      {
         connection->rollback();
         tell(0, "Error: Recording table update failed, trying again later (%d recordings processed)", count);
         return fail;
      }

      fsk = commonFoldersAuto() ? ri.fsk : isProtected(ri.fileName.c_str());

      recordingListDb->clear();

      recordingListDb->setValue("MD5PATH", md5path);
      recordingListDb->setValue("STARTTIME", ri.start);
      recordingListDb->setValue("OWNER", owner);

      insert = !recordingListDb->find();
      recordingListDb->clearChanged();

      // an other VDR cares about this row, except this one is recording

      if (common && !insert && !recordingListDb->hasValue("STATE", "D") && ri.inUse != ruTimer
          && share.vdrs.count(notNull(recordingListDb->getStrValue("VDRUUID"), "")))
      {
         recordingListDb->reset();
         otherCnt++;
         continue;
      }

      // base data ..

      recordingListDb->setValue("STATE", ri.inUse == ruTimer ? "R" : "F");
      recordingListDb->setValue("INUSE", ri.inUse);
      recordingListDb->setValue("PATH", ri.fileName.c_str()+pathOffset);
      recordingListDb->setValue("NAME", ri.baseName.c_str());
      recordingListDb->setValue("FOLDER", ri.folder.c_str());
      recordingListDb->setValue("DESCRIPTION", ri.description.c_str());
      recordingListDb->setValue("DURATION", ri.length);
      recordingListDb->setValue("EVENTID", ri.eventId);
      recordingListDb->setValue("CHANNELID", ri.channelId.c_str());
      recordingListDb->setValue("FSK", fsk);

      if (ri.doneId > 0)
         recordingListDb->setValue("DONEID", ri.doneId);

      // without errors there is nothing to look for, else see updateRecordingErrors()

      if (!ri.errors && !ri.inUse && !recordingListDb->hasValue("ERRSOURCE", "N"))
      {
         recordingListDb->setValue("ERRSPOTS", 0L);
         recordingListDb->setValue("ERRSPOTSBC", 0L);
         recordingListDb->setValue("ERRINFO", "");
         recordingListDb->setValue("ERRSOURCE", "N");
         recordingListDb->setValue("ERRCHECK", 0L);      // classify again if errors are reported later
      }

      if (ri.longdescription.length())
         recordingListDb->setValue("LONGDESCRIPTION", ri.longdescription.c_str());

      // scraping relevand data ..

      baseChanges = recordingListDb->getChanges();

      recordingListDb->setValue("TITLE", title);
      recordingListDb->setValue("SHORTTEXT", subTitle);

      // load event details

      cEventDetails evd;
      if (ri.hasChannel) evd.setValue("CHANNELNAME", ri.channelName.c_str());
      evd.loadFromFs(ri.fileName.c_str(), recordingListDb->getRow(), no);
      evd.updateToRow(recordingListDb->getRow());

      // any scrap relevand data changed?

      if (recordingListDb->getChanges() > baseChanges)
      {
         recordingListDb->setValue("SCRNEW", yes);     // force scrap
         recordingListDb->setValue("SCRSP", time(0));  // force load from vdr
      }

      // don't toggle uuid if already set!

      if (common || recordingListDb->getValue("VDRUUID")->isNull())
          recordingListDb->setValue("VDRUUID", Epg2VdrConfig.uuid);

      if (recordingListDb->getValue("IMGID")->isEmpty())
      {
         md5Buf md5ImgId;
         std::string s = std::string(title) + std::string(subTitle);
         createMd5(s.c_str(), md5ImgId);
         recordingListDb->setValue("IMGID", md5ImgId);
      }

      if (insert || recordingListDb->getChanges())
      {
         insert ? insCnt++ : updCnt++;
         tell(2, "Info: '%s' recording '%s / %s' due to %d changes [%s]", insert ? "Insert" : "Update",
              title, subTitle, recordingListDb->getChanges(), recordingListDb->getChangedFields().c_str());
         recordingListDb->store();
      }

      // check recording image table

      {
         recordingImagesDb->clear();
         recordingImagesDb->setValue("IMGID", recordingListDb->getStrValue("IMGID"));
         recordingImagesDb->setValue("LFN", 0);

         if (!recordingImagesDb->find())
         {
            const char* ext = ".jpg";
            MemoryStruct data;
            struct dirent* dirent {};
            DIR* dir {};
            char* recdir {};
            int lfn {0};

            // we don't have a image, check filesystem

            asprintf(&recdir, "%s/%s", videoBasePath, recordingListDb->getStrValue("PATH"));
            dir = opendir(recdir);

            if (!dir)
               tell(1, "Can't open directory '%s', '%s'", recdir, strerror(errno));

            free(recdir);

            while (dir && (dirent = readdir(dir)))
            {
               // check extension

               if (strncmp(dirent->d_name + strlen(dirent->d_name) - strlen(ext), ext, strlen(ext)) != 0)
                  continue;

               char* imgPath {};
               asprintf(&imgPath, "%s/%s/%s", videoBasePath, recordingListDb->getStrValue("PATH"), dirent->d_name);

               tell(0, "%s'found image for '%s' [%s]", fileExists(imgPath) ? "" : "Don't ",
                    recordingListDb->getStrValue("TITLE"), imgPath);

               if (loadFromFile(imgPath, &data) == success)
               {
                  if (data.size < (unsigned long)imageDb->getField("IMAGE")->getSize())
                  {
                     recordingImagesDb->setValue("IMGID", recordingListDb->getStrValue("IMGID"));
                     recordingImagesDb->setValue("LFN", lfn++);
                     recordingImagesDb->setValue("IMAGE", data.memory, data.size);
                     recordingImagesDb->setValue("TITLE", recordingListDb->getStrValue("TITLE"));
                     recordingImagesDb->setValue("SHORTTEXT", recordingListDb->getStrValue("SHORTTEXT"));
                     recordingImagesDb->store();
                  }
               }

               free(imgPath);
            }

            if (dir)
               closedir(dir);
         }

         recordingImagesDb->reset();
      }

      count++;
      recordingListDb->reset();
   }

   // connection lost -> the server has dropped the transaction, the caller keeps the trigger

   if (connection->commit() != success || !dbConnected())
   {
      tell(0, "Error: Recording table update failed, trying again later (%d recordings processed)", count);
      return fail;
   }

   tell(0, "Info: Found %d recordings; %d inserted; %d updated and %d directories", count, insCnt, updCnt, dirCnt);

   if (otherCnt)
      tell(0, "Info: %d further recordings are listed by the other VDRs", otherCnt);

   if (missCnt)
      tell(0, "Info: %d recordings known by VDR aren't available now", missCnt);

   // create info files for new recordings

   updatePendingRecordingInfoFiles();

   return success;
}

//***************************************************************************
// Update Recording Directory
//***************************************************************************

int cUpdate::updateRecordingDirectory(const char* name, int hierarchyLevels)
{
   int cnt = 0;
   char* dir = strdup(name);
   char* pos = strrchr(dir, '~');

   if (pos)
   {
      *pos = 0;

      for (int level = 0; level < hierarchyLevels; level++)
      {
         recordingDirDb->clear();
         recordingDirDb->setValue("VDRUUID", Epg2VdrConfig.uuid);
         recordingDirDb->setValue("DIRECTORY", dir);

         if (!recordingDirDb->find())
         {
            cnt++;
            recordingDirDb->store();
         }

         recordingDirDb->reset();

         char* pos = strrchr(dir, '~');
         if (pos) *pos=0;
      }
   }

   free(dir);

   return cnt;
}
