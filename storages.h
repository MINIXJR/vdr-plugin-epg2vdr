/*
 * storages.h: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#ifndef __EPG2VDR_STORAGES_H
#define __EPG2VDR_STORAGES_H

#include <map>
#include <set>
#include <string>
#include <vector>

#include <vdr/thread.h>

#include "lib/common.h"
#include "lib/db.h"

//***************************************************************************
// Recording Storages
//  - decide whether a recording of the database which VDR doesn't know was
//    deleted or whether only its storage (NAS, USB disk, ...) is missing
//  - independent of the way the storage gets connected (autofs, fstab,
//    links created by a script or a service, ...)
//
//  - detect the storages which are used in common with other VDRs
//
//  Usage: begin(), keep() for each recording VDR doesn't know, end()
//***************************************************************************

class cRecordingStorages
{
   public:

      // recordings: all recordings known by VDR, path relative to the video directory
      // common:     we also care about the common recordings (NAS) of the other VDRs

      int begin(cDbConnection* connection, const char* aUuid, const std::string& aVideoDir,
                const std::set<std::string>& recordings, int aKeepDays, int commonRecFolder);
      bool keep(const std::string& recording, bool own);   // no -> the recording is deleted
      int end();                                           // store the state

      bool isCheckDue() const;                             // count the days without a storage
      void close();                                        // before the connection is deleted

      // where the recording is located, only used if the common folders are detected automatically

      struct Share
      {
         enum Kind
         {
            kPrivate,       // only available for this VDR
            kCommon,        // located at a network drive, one row for all VDRs
            kOther,         // located at the video directory of an other VDR, listed by this one
            kMissing        // network drive which isn't available now
         };

         struct Other
         {
            std::string uuid;
            std::string path;                    // relative to the video directory of the other VDR
         };

         Kind kind {kPrivate};
         std::set<std::string> vdrs;             // other VDRs which care about this common folder now
         std::vector<Other> others;
      };

      Share shareOf(const std::string& recording) const;   // thread safe

      // is the recording listed by this VDR with this path the same one as ours?

      bool isSameLocation(const std::string& recording, const std::string& vdrUuid) const;

      // other VDRs which detect the common folders automatically

      bool isAutoVdr(const std::string& vdrUuid) const;
      bool hasAutoVdrs() const;

   private:

      enum Status
      {
         sUnknown,       // not checked during this pass
         sAvailable,
         sMissing,
         sExpired        // missing for more than keepDays
      };

      struct Storage
      {
         std::string mountPoint;       // of the file system, empty -> not known yet
         std::string source;           // location of a network drive, empty for a local one
         int missingDays {0};          // days we noticed it's missing, 0 -> available
         time_t lastMissing {0};       // last time missingDays was incremented
         Status status {sUnknown};

         bool operator != (const Storage& o) const
         { return mountPoint != o.mountPoint || source != o.source || missingDays != o.missingDays || lastMissing != o.lastMissing; }
      };

      typedef std::map<std::string, Storage> Storages;     // by path relative to the video directory,
                                                           //   "" -> the video directory itself
      int open(cDbConnection* connection);
      int load();
      int store(const std::string& path, const Storage& storage);
      int remove(const std::string& path);
      int countRecordings(bool common, int& count);

      typedef std::vector<std::vector<std::string>> Rows;

      int select(const std::string& stmt, unsigned int columns, Rows& rows);

      struct Location
      {
         std::string path;             // of the storage
         std::string source;
         bool missing;
      };

      struct Remote                    // an other VDR
      {
         std::string name;
         bool automatic {false};       // detects the common folders too
         bool alive {false};
         std::vector<Location> locations;
      };

      int loadRemotes();
      int detectShares();
      static const Location* locationOf(const std::vector<Location>& locations, const std::string& recording,
                                        std::string& location);
      void learn(const std::string& path);
      Status check(const std::string& path, Storage& storage);
      bool isAvailable(const std::string& path, const Storage& storage) const;
      bool isExternal(const std::string& path) const;
      std::string deadLinkOf(const std::string& recording) const;
      std::string fullPath(const std::string& path) const;

      static std::string mountPointOf(const std::string& path);
      static std::string sourceOf(const std::string& path);
      static std::string shortHost(const std::string& host);
      static bool isBelow(const std::string& path, const std::string& parent);

      std::string uuid;
      std::string videoDir;
      dev_t videoDev {0};
      int keepDays {0};
      bool allMissing {false};         // VDR doesn't know any recording

      Storages storages;
      Storages published;              // content of the database

      mutable cMutex sharesMutex;
      std::map<std::string, Share> shares;       // by path of the storage
      std::vector<Location> ownLocations;
      std::map<std::string, Remote> remotes;     // by uuid
      mutable std::set<std::string> conflicts;   // already reported

      cDbConnection* connection {};

      cDbTable* storageDb {};
      cDbTable* recordingListDb {};
      cDbStatement* selectStorages {};
};

//***************************************************************************
#endif // __EPG2VDR_STORAGES_H
