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

#include "lib/common.h"
#include "lib/db.h"

//***************************************************************************
// Recording Storages
//  - decide whether a recording of the database which VDR doesn't know was
//    deleted or whether only its storage (NAS, USB disk, ...) is missing
//  - independent of the way the storage gets connected (autofs, fstab,
//    links created by a script or a service, ...)
//
//  Usage: begin(), keep() for each recording VDR doesn't know, end()
//***************************************************************************

class cRecordingStorages
{
   public:

      // recordings: all recordings known by VDR, path relative to the video directory
      // common:     we also care about the common recordings (NAS) of the other VDRs

      int begin(cDbConnection* connection, const char* aUuid, const std::string& aVideoDir,
                const std::set<std::string>& recordings, int aKeepDays, bool common);
      bool keep(const std::string& recording, bool own);   // no -> the recording is deleted
      int end();                                           // store the state

      bool isCheckDue() const;                             // count the days without a storage
      void close();                                        // before the connection is deleted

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
         int missingDays {0};          // days we noticed it's missing, 0 -> available
         time_t lastMissing {0};       // last time missingDays was incremented
         Status status {sUnknown};

         bool operator != (const Storage& o) const
         { return mountPoint != o.mountPoint || missingDays != o.missingDays || lastMissing != o.lastMissing; }
      };

      typedef std::map<std::string, Storage> Storages;     // by path relative to the video directory,
                                                           //   "" -> the video directory itself
      int open(cDbConnection* connection);
      int load();
      int store(const std::string& path, const Storage& storage);
      int remove(const std::string& path);
      int countRecordings(bool common, int& count);

      void learn(const std::string& path);
      Status check(const std::string& path, Storage& storage);
      bool isAvailable(const std::string& path, const Storage& storage) const;
      bool isExternal(const std::string& path) const;
      std::string deadLinkOf(const std::string& recording) const;
      std::string fullPath(const std::string& path) const;

      static std::string mountPointOf(const std::string& path);
      static bool isBelow(const std::string& path, const std::string& parent);

      std::string uuid;
      std::string videoDir;
      dev_t videoDev {0};
      int keepDays {0};
      bool allMissing {false};         // VDR doesn't know any recording

      Storages storages;
      Storages published;              // content of the database

      cDbTable* storageDb {};
      cDbTable* recordingListDb {};
      cDbStatement* selectStorages {};
};

//***************************************************************************
#endif // __EPG2VDR_STORAGES_H
