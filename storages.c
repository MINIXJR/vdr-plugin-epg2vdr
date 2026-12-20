/*
 * storages.c: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "plgconfig.h"
#include "storages.h"

//***************************************************************************
// Open / Close
//***************************************************************************

int cRecordingStorages::open(cDbConnection* aConnection)
{
   if (storageDb)
      return success;

   connection = aConnection;

   int status = success;

   storageDb = new cDbTable(connection, "vdrstorages");
   recordingListDb = new cDbTable(connection, "recordinglist");

   if (storageDb->open() != success || recordingListDb->open() != success)
      status = fail;

   if (status == success)
   {
      // select path, mountpoint, source, missingdays, lastmissing
      //   from vdrstorages where vdruuid = ?

      selectStorages = new cDbStatement(storageDb);

      selectStorages->build("select ");
      selectStorages->bind("PATH", cDBS::bndOut);
      selectStorages->bind("MOUNTPOINT", cDBS::bndOut, ", ");
      selectStorages->bind("SOURCE", cDBS::bndOut, ", ");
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

int cRecordingStorages::begin(cDbConnection* aConnection, const char* aUuid, const std::string& aVideoDir,
                              const std::set<std::string>& recordings, int aKeepDays, int commonRecFolder)
{
   struct stat st;
   int count {0};

   uuid = aUuid;
   videoDir = aVideoDir;
   keepDays = aKeepDays;
   videoDev = stat(videoDir.c_str(), &st) == 0 ? st.st_dev : 0;

   if (open(aConnection) != success || load() != success)
      return fail;

   // VDR doesn't know any recording -> something is wrong with the video directory. Don't care
   //   about a single recording, deleting the last one is not suspicious

   if (recordings.empty() && countRecordings(commonRecFolder == cEpg2VdrConfig::crfAll, count) != success)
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

   // left over from a former link or mount, nested storages are handled as one

   for (auto it = storages.begin(); it != storages.end(); )
   {
      const std::string& path = it->first;

      bool nested = it->second.status == sUnknown
         && std::any_of(storages.begin(), storages.end(), [&path](const Storages::value_type& s)
            { return !s.first.empty() && s.second.status == sAvailable && isBelow(path, s.first); });

      it = nested ? storages.erase(it) : std::next(it);
   }

   if (loadRemotes() != success)
      return fail;

   if (commonRecFolder == cEpg2VdrConfig::crfAuto)
      return detectShares();

   cMutexLock lock(&sharesMutex);
   shares.clear();

   return success;
}

//***************************************************************************
// Load Remotes
//  - storages of the other VDRs, also of the ones which are off
//***************************************************************************

int cRecordingStorages::loadRemotes()
{
   std::map<std::string, Remote> found;
   Rows rows;

   // a VDR which is off (or crashed) can't care about the recordings

   if (select("select uuid, name, ifnull(usecommonrecfolder, 0) = " + std::to_string(cEpg2VdrConfig::crfAuto)
              + ", state = 'attached' and updsp > unix_timestamp() - " + std::to_string(tmeSecondsPerHour)
              + " from vdrs where uuid <> '" + uuid + "' and uuid <> 'epgd'", 4, rows) != success)
      return fail;

   for (const auto& r : rows)
   {
      Remote& remote = found[r[0]];

      remote.name = r[1];
      remote.automatic = r[2] == "1";
      remote.alive = r[3] == "1";
   }

   rows.clear();

   if (select("select vdruuid, path, source, missingdays > 0 from vdrstorages where vdruuid <> '" + uuid + "'",
              4, rows) != success)
      return fail;

   for (const auto& r : rows)
   {
      auto it = found.find(r[0]);

      if (it != found.end())
         it->second.locations.push_back({ r[1], r[2], r[3] == "1" });
   }

   std::vector<Location> own;

   for (const auto& s : storages)
      own.push_back({ s.first, s.second.source, s.second.status != sAvailable });

   cMutexLock lock(&sharesMutex);
   remotes.swap(found);
   ownLocations.swap(own);

   return success;
}

//***************************************************************************
// Detect Shares
//  - a network drive is used in common with the other VDRs, except it's the video
//    directory of an other VDR - this one lists its recordings itself
//***************************************************************************

int cRecordingStorages::detectShares()
{
   std::map<std::string, Share> found;
   Rows vdrs;

   if (select("select uuid, name, ip, videodir from vdrs where uuid <> '" + uuid + "'"
              " and uuid <> 'epgd' and videodir <> ''", 4, vdrs) != success)
      return fail;

   for (const auto& s : storages)
   {
      const std::string& source = s.second.source;
      Share& share = found[s.first];

      if (s.second.status != sAvailable)
      {
         share.kind = Share::kMissing;
         continue;
      }

      if (source.empty())
         continue;                     // local, also if it is located below a network drive

      size_t pos = source.find(":/");
      std::string host = source.substr(0, pos);
      std::string dir = source.substr(pos + 1);

      for (const auto& vdr : vdrs)
      {
         if (host != shortHost(vdr[1]) && host != vdr[2])
            continue;

         if (dir == vdr[3])
            share.others.push_back({ vdr[0], "" });
         else if (isBelow(dir, vdr[3]))
            share.others.push_back({ vdr[0], dir.substr(vdr[3].length() + 1) + "/" });
      }

      share.kind = share.others.empty() ? Share::kCommon : Share::kOther;
   }

   cMutexLock lock(&sharesMutex);
   shares.swap(found);

   return success;
}

//***************************************************************************
// Location Of
//  - where the recording is located at the network, empty if it is a local one.
//    The VDRs may have mounted the same drive at different levels
//***************************************************************************

const cRecordingStorages::Location* cRecordingStorages::locationOf(const std::vector<Location>& locations,
                                                                   const std::string& recording, std::string& location)
{
   const Location* storage {};

   location.clear();

   for (const auto& l : locations)
   {
      if (isBelow(recording, l.path) && (!storage || l.path.length() > storage->path.length()))
         storage = &l;
   }

   if (storage && !storage->source.empty())
      location = storage->source + (storage->source.back() == '/' ? "" : "/")
         + recording.substr(storage->path.empty() ? 0 : storage->path.length() + 1);

   return storage;
}

//***************************************************************************
// Share Of
//***************************************************************************

cRecordingStorages::Share cRecordingStorages::shareOf(const std::string& recording) const
{
   cMutexLock lock(&sharesMutex);
   const std::string* path {};
   Share share;

   for (const auto& s : shares)
   {
      if (isBelow(recording, s.first) && (!path || s.first.length() > path->length()))
      {
         path = &s.first;
         share = s.second;
      }
   }

   if (!path)
      return share;

   for (auto& other : share.others)
      other.path += recording.substr(path->empty() ? 0 : path->length() + 1);

   if (share.kind != Share::kCommon)
      return share;

   std::string own;
   const Location* ownStorage = locationOf(ownLocations, recording, own);

   for (const auto& r : remotes)
   {
      std::string location;
      const Remote& remote = r.second;
      const Location* storage {};

      if (remote.automatic && remote.alive)
         storage = locationOf(remote.locations, recording, location);

      if (!storage || storage->missing || location.empty())
         continue;

      if (location == own)
      {
         share.vdrs.insert(r.first);
         continue;
      }

      // same name, but something else -> would be the same row

      if (conflicts.insert(*path + "\n" + ownStorage->source + "\n" + storage->source).second)
         tell(0, "Info: Recording storage '%s' is located at '%s', but '%s' of VDR '%s' at '%s'"
              " -> not used as common folder", fullPath(*path).c_str(), ownStorage->source.c_str(),
              storage->path.c_str(), remote.name.c_str(), storage->source.c_str());

      share.kind = Share::kPrivate;
   }

   return share;
}

//***************************************************************************
// Is Same Location
//***************************************************************************

bool cRecordingStorages::isSameLocation(const std::string& recording, const std::string& vdrUuid) const
{
   cMutexLock lock(&sharesMutex);
   std::string own, location;
   auto it = remotes.find(vdrUuid);

   if (it == remotes.end())
      return false;

   locationOf(ownLocations, recording, own);
   locationOf(it->second.locations, recording, location);

   return !own.empty() && own == location;
}

bool cRecordingStorages::isAutoVdr(const std::string& vdrUuid) const
{
   cMutexLock lock(&sharesMutex);
   auto it = remotes.find(vdrUuid);

   return it != remotes.end() && it->second.automatic;
}

bool cRecordingStorages::hasAutoVdrs() const
{
   cMutexLock lock(&sharesMutex);

   for (const auto& r : remotes)
   {
      if (r.second.automatic)
         return true;
   }

   return false;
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

   const std::string source = sourceOf(fullPath(path));

   // recordings made while the storage isn't mounted are located at the directory of
   //   the mount point (at the local file system above), that's not our storage

   auto it = storages.find(path);

   if (it != storages.end() && !it->second.mountPoint.empty() && source.empty()
       && it->second.mountPoint != mountPoint && isBelow(it->second.mountPoint, mountPoint))
      return;

   storages[path].mountPoint = mountPoint;
   storages[path].source = source;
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
   for (const auto& p : published)
   {
      if (storages.find(p.first) == storages.end() && remove(p.first) != success)
         return fail;
   }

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

      // not used by VDR anymore? A network drive which is gone must not block the other VDRs

      if (storage.status == sUnknown && !storage.source.empty() && !allMissing)
         check(path, storage);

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

// location of a directory at a network drive '<host>:<directory>', empty if it is a local one.
//   Has to be the same on all VDRs, regardless where they have mounted it

std::string cRecordingStorages::sourceOf(const std::string& path)
{
   static const std::set<std::string> networkTypes
   {
      "nfs", "nfs4", "cifs", "smb3", "ceph", "glusterfs", "fuse.glusterfs", "fuse.sshfs"
   };

   char* tmp = realpath(path.c_str(), 0);

   if (!tmp)
      return "";

   const std::string real = tmp;
   free(tmp);

   // <id> <parent> <dev> <root> <mount point> <options> [<tags>] - <type> <source> <options>
   //   blanks, ... are octal escaped

   auto unescape = [](const std::string& s)
   {
      std::string result;

      for (size_t i = 0; i < s.length(); i++)
      {
         if (s[i] == '\\' && i + 3 < s.length())
         {
            result += (char)strtol(s.substr(i+1, 3).c_str(), 0, 8);
            i += 3;
         }
         else
            result += s[i];
      }

      return result;
   };

   std::ifstream mounts("/proc/self/mountinfo");
   std::string line, mountPoint, root, type, source;
   bool found {false};

   while (std::getline(mounts, line))
   {
      std::string skip, r, m, t, s;
      size_t pos = line.find(" - ");

      if (pos == std::string::npos)
         continue;

      std::istringstream head(line), tail(line.substr(pos + 3));

      head >> skip >> skip >> skip >> r >> m;
      tail >> t >> s;
      m = unescape(m);

      // the last one wins, it hides the ones mounted before

      if ((real == m || isBelow(real, m)) && (!found || m.length() >= mountPoint.length()))
      {
         found = true;
         mountPoint = m;
         root = unescape(r);
         type = t;
         source = unescape(s);
      }
   }

   if (!found || networkTypes.find(type) == networkTypes.end())
      return "";

   // //host/share -> host:/share

   if (source.compare(0, 2, "//") == 0)
   {
      size_t pos = source.find('/', 2);

      if (pos == std::string::npos)
         return "";

      source = source.substr(2, pos - 2) + ":" + source.substr(pos);
   }

   size_t pos = source.find(":/");

   if (pos == std::string::npos)
      return "";

   std::string dir = source.substr(pos + 1);
   std::string below = mountPoint == "/" ? real : real.substr(mountPoint.length());

   // the sub directory of a cifs mount is also part of the source

   if (dir.length() >= root.length() && dir.compare(dir.length() - root.length(), root.length(), root) == 0)
      root.clear();

   for (const auto& part : { root, below })
   {
      while (!dir.empty() && dir.back() == '/')
         dir.pop_back();

      dir += part;
   }

   while (dir.length() > 1 && dir.back() == '/')
      dir.pop_back();

   // the user of sshfs doesn't matter

   std::string host = source.substr(0, pos);
   size_t at = host.rfind('@');

   return shortHost(at == std::string::npos ? host : host.substr(at + 1)) + ":" + dir;
}

// host name in lower case without the domain, ip addresses are left as they are

std::string cRecordingStorages::shortHost(const std::string& host)
{
   std::string name = host;

   std::transform(name.begin(), name.end(), name.begin(), ::tolower);

   if (name.find_first_not_of("0123456789.") == std::string::npos || name.find(':') != std::string::npos)
      return name;

   return name.substr(0, name.find('.'));
}

//***************************************************************************
// Database
//***************************************************************************

int cRecordingStorages::select(const std::string& stmt, unsigned int columns, Rows& rows)
{
   MYSQL_RES* res {};

   if (connection->query("%s", stmt.c_str()) != success || !(res = mysql_store_result(connection->getMySql())))
      return fail;

   while (MYSQL_ROW data = mysql_fetch_row(res))
   {
      std::vector<std::string> row;

      for (unsigned int i = 0; i < columns; i++)
         row.push_back(notNull(data[i], ""));

      rows.push_back(row);
   }

   mysql_free_result(res);

   return success;
}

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
      s.source = notNull(storageDb->getStrValue("SOURCE"), "");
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
   storageDb->setValue("SOURCE", storage.source.c_str());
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
