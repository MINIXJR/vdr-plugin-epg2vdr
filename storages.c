/*
 * storages.c: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "storages.h"

//***************************************************************************
// Open / Close
//***************************************************************************

int cRecordingStorages::open(cDbConnection* connection)
{
   if (storageDb)
      return success;

   int status = success;

   storageDb = new cDbTable(connection, "vdrstorages");
   recordingListDb = new cDbTable(connection, "recordinglist");

   if (storageDb->open() != success || recordingListDb->open() != success)
      status = fail;

   if (status == success)
   {
      // select path, mountpoint, missingdays, lastmissing
      //   from vdrstorages where vdruuid = ?

      selectStorages = new cDbStatement(storageDb);

      selectStorages->build("select ");
      selectStorages->bind("PATH", cDBS::bndOut);
      selectStorages->bind("MOUNTPOINT", cDBS::bndOut, ", ");
      selectStorages->bind("MISSINGDAYS", cDBS::bndOut, ", ");
      selectStorages->bind("LASTMISSING", cDBS::bndOut, ", ");
      selectStorages->build(" from %s where ", storageDb->TableName());
      selectStorages->bind("VDRUUID", cDBS::bndIn | cDBS::bndSet);

      status = selectStorages->prepare();
   }

   if (status != success)
   {
      close();
      return fail;
   }

   return success;
}

void cRecordingStorages::close()
{
   delete selectStorages;      selectStorages = 0;
   delete storageDb;           storageDb = 0;
   delete recordingListDb;     recordingListDb = 0;
}

//***************************************************************************
// Begin
//***************************************************************************

int cRecordingStorages::begin(cDbConnection* connection, const char* aUuid, const std::string& aVideoDir,
                              const std::set<std::string>& recordings, int aKeepDays, bool common)
{
   struct stat st;
   int count {0};

   uuid = aUuid;
   videoDir = aVideoDir;
   keepDays = aKeepDays;
   videoDev = stat(videoDir.c_str(), &st) == 0 ? st.st_dev : 0;

   if (open(connection) != success || load() != success)
      return fail;

   // VDR doesn't know any recording -> something is wrong with the video directory. Don't care
   //   about a single recording, deleting the last one is not suspicious

   if (recordings.empty() && countRecordings(common, count) != success)
      return fail;

   allMissing = count > 1;

   // take over the storages in use

   if (!recordings.empty())
      learn("");

   // directories which are a link or located at an other file system than the video
   //   directory. Nested storages are handled as one.

   std::map<std::string, bool> checked;

   for (const auto& recording : recordings)
   {
      for (size_t pos = recording.find('/'); pos != std::string::npos; pos = recording.find('/', pos+1))
      {
         std::string path = recording.substr(0, pos);
         auto it = checked.find(path);

         if (it == checked.end())
         {
            it = checked.emplace(path, isExternal(path)).first;

            if (it->second)
               learn(path);
         }

         if (it->second)
            break;
      }
   }

   return success;
}

//***************************************************************************
// Learn
//  - VDR knows recordings below this path, remember where it is mounted
//***************************************************************************

void cRecordingStorages::learn(const std::string& path)
{
   std::string mountPoint = mountPointOf(fullPath(path));

   if (mountPoint.empty())
      return;

   // recordings made while the storage isn't mounted are located at the directory of
   //   the mount point (at the file system above), that's not our storage

   auto it = storages.find(path);

   if (it != storages.end() && !it->second.mountPoint.empty()
       && it->second.mountPoint != mountPoint && isBelow(it->second.mountPoint, mountPoint))
      return;

   storages[path].mountPoint = mountPoint;
   storages[path].status = sAvailable;
}

//***************************************************************************
// Keep
//  - VDR doesn't know this recording
//***************************************************************************

bool cRecordingStorages::keep(const std::string& recording, bool own)
{
   struct stat st;
   std::string path;
   const std::string file = fullPath(recording);

   for (const auto& s : storages)
   {
      if (!allMissing && s.first.length() > path.length() && isBelow(recording, s.first))
         path = s.first;
   }

   // a storage we have never seen available

   if (path.empty() && !allMissing)
      path = deadLinkOf(recording);

   switch (check(path, storages[path]))
   {
      case sMissing: return true;
      case sExpired: return !own;      // the other VDRs may still have access to it
      default: break;
   }

   // the storage is available -> have a look at the recording itself,
   //   it isn't deleted if VDR has not read it (again) yet

   if (lstat(file.c_str(), &st) == 0)
      return true;

   if (errno != ENOENT && errno != ENOTDIR)
      return true;

   // has the storage gone since the check at the beginning of this pass?

   return !isAvailable(path, storages[path]);
}

//***************************************************************************
// End
//***************************************************************************

int cRecordingStorages::end()
{
   for (auto it = storages.begin(); it != storages.end(); )
   {
      const std::string& path = it->first;
      Storage& storage = it->second;

      if (storage.status == sUnknown && storage.missingDays && !allMissing)
      {
         // missing, but there are no recordings left we have to care about

         if (remove(path) != success)
            return fail;

         it = storages.erase(it);
         continue;
      }

      if (storage.status == sAvailable && storage.missingDays)
      {
         tell(0, "Info: Recording storage '%s' is available again", fullPath(path).c_str());
         storage.missingDays = 0;
         storage.lastMissing = 0;
      }

      auto p = published.find(path);

      if ((p == published.end() || p->second != storage) && store(path, storage) != success)
         return fail;

      ++it;
   }

   return success;
}

//***************************************************************************
// Check
//***************************************************************************

cRecordingStorages::Status cRecordingStorages::check(const std::string& path, Storage& storage)
{
   const time_t now = time(0);

   if (storage.status != sUnknown)
      return storage.status;

   if (!allMissing && isAvailable(path, storage))
      return storage.status = sAvailable;

   if (!storage.missingDays)
      tell(0, "Info: Recording storage '%s' isn't available, keeping its recordings at the database",
           fullPath(path).c_str());

   // count only the days on which we noticed it, not the time VDR was off

   if (!storage.missingDays || now - storage.lastMissing >= tmeSecondsPerDay)
   {
      storage.missingDays++;
      storage.lastMissing = now;
   }

   // keepDays 0 -> without limit

   if (!keepDays || storage.missingDays <= keepDays)
      return storage.status = sMissing;

   tell(0, "Info: Recording storage '%s' is missing for more than %d days, no longer keeping its recordings",
        fullPath(path).c_str(), keepDays);

   return storage.status = sExpired;
}

//***************************************************************************
// Is Check Due
//***************************************************************************

bool cRecordingStorages::isCheckDue() const
{
   for (const auto& s : storages)
   {
      if (allMissing && !s.first.empty())
         continue;                     // not checked, see keep()

      if (s.second.missingDays && time(0) - s.second.lastMissing >= tmeSecondsPerDay)
         return true;
   }

   return false;
}

//***************************************************************************
// Is Available
//  - not available if the link or directory is missing, the link is dead,
//    the file system isn't mounted or if it is empty
//***************************************************************************

bool cRecordingStorages::isAvailable(const std::string& path, const Storage& storage) const
{
   if (!path.empty() && !isExternal(path))
      return false;

   std::string mountPoint = mountPointOf(fullPath(path));

   if (mountPoint.empty() || (!storage.mountPoint.empty() && storage.mountPoint != mountPoint))
      return false;

   DIR* dir = opendir(fullPath(path).c_str());

   if (!dir)
      return false;

   bool empty {true};

   while (dirent* entry = readdir(dir))
   {
      if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
      {
         empty = false;
         break;
      }
   }

   closedir(dir);

   return !empty;
}

//***************************************************************************
// File System Helpers
//***************************************************************************

std::string cRecordingStorages::fullPath(const std::string& path) const
{
   return path.empty() ? videoDir : videoDir + "/" + path;
}

bool cRecordingStorages::isBelow(const std::string& path, const std::string& parent)
{
   if (parent.empty() || parent == "/")
      return true;

   return path.compare(0, parent.length()+1, parent + "/") == 0;
}

// link or located at an other file system than the video directory?

bool cRecordingStorages::isExternal(const std::string& path) const
{
   struct stat st;

   if (lstat(fullPath(path).c_str(), &st) != 0)
      return false;

   return S_ISLNK(st.st_mode) || st.st_dev != videoDev;
}

// the first dead link above the recording, empty if there is none

std::string cRecordingStorages::deadLinkOf(const std::string& recording) const
{
   struct stat st;

   for (size_t pos = recording.find('/'); pos != std::string::npos; pos = recording.find('/', pos+1))
   {
      std::string path = recording.substr(0, pos);

      if (lstat(fullPath(path).c_str(), &st) != 0)
         break;

      if (S_ISLNK(st.st_mode) && stat(fullPath(path).c_str(), &st) != 0)
         return path;
   }

   return "";
}

// topmost directory of the file system the path (links resolved) is located at

std::string cRecordingStorages::mountPointOf(const std::string& path)
{
   struct stat st, parentSt;
   char* real = realpath(path.c_str(), 0);

   if (!real)
      return "";

   std::string dir = real;
   free(real);

   // the trailing '/.' triggers the mount of an expired automount

   if (stat((dir + "/.").c_str(), &st) != 0)
      return "";

   while (dir != "/")
   {
      size_t pos = dir.rfind('/');
      std::string parent = pos ? dir.substr(0, pos) : "/";

      if (stat(parent.c_str(), &parentSt) != 0 || parentSt.st_dev != st.st_dev)
         break;

      dir = parent;
   }

   return dir;
}

//***************************************************************************
// Database
//***************************************************************************

int cRecordingStorages::load()
{
   published.clear();

   storageDb->clear();
   storageDb->setValue("VDRUUID", uuid.c_str());

   int f = selectStorages->find();

   if (f == fail)
      return fail;

   for (; f; f = selectStorages->fetch())
   {
      Storage& s = published[notNull(storageDb->getStrValue("PATH"), "")];

      s.mountPoint = notNull(storageDb->getStrValue("MOUNTPOINT"), "");
      s.missingDays = storageDb->getIntValue("MISSINGDAYS");
      s.lastMissing = storageDb->getIntValue("LASTMISSING");
   }

   selectStorages->freeResult();
   storages = published;

   return success;
}

int cRecordingStorages::store(const std::string& path, const Storage& storage)
{
   md5Buf md5path;

   createMd5(path.c_str(), md5path);

   storageDb->clear();
   storageDb->setValue("VDRUUID", uuid.c_str());
   storageDb->setValue("MD5PATH", md5path);
   storageDb->find();

   storageDb->setValue("PATH", path.c_str());
   storageDb->setValue("MOUNTPOINT", storage.mountPoint.c_str());
   storageDb->setValue("MISSINGDAYS", storage.missingDays);
   storageDb->setValue("LASTMISSING", (long)storage.lastMissing);

   int status = storageDb->store();

   storageDb->reset();

   return status;
}

int cRecordingStorages::remove(const std::string& path)
{
   md5Buf md5path;

   createMd5(path.c_str(), md5path);

   return storageDb->deleteWhere("vdruuid = '%s' and md5path = '%s'", uuid.c_str(), md5path);
}

int cRecordingStorages::countRecordings(bool common, int& count)
{
   std::string where = "(state <> 'D' or state is null) and (vdruuid = '" + uuid + "'"
      + (common ? " or owner = ''" : "") + ")";

   return recordingListDb->countWhere(where.c_str(), count);
}
