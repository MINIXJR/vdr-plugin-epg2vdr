/*
 * recerrors.c: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <limits.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>

#include <algorithm>

#include <vdr/videodir.h>

#include "lib/common.h"
#include "update.h"
#include "recerrors.h"

//***************************************************************************
// Recording Errors Of / Done Id Of
//***************************************************************************

int recordingErrorsOf(const cRecordingInfo* info)
{
#if VDRVERSNUM >= 20702
   return info->Errors();        // -1 if undefined
#else
   return na;
#endif
}

int doneIdOf(const cRecordingInfo* info)
{
   static const char* tag = "<doneid>";

   const char* p = info->Aux() ? strstr(info->Aux(), tag) : 0;

   return p ? atoi(p + strlen(tag)) : 0;
}

//***************************************************************************
// Object
//***************************************************************************

cRecordingErrors::cRecordingErrors(const Recording& aRecording, int aTolerance)
   : recording(aRecording),
     tolerance(aTolerance)
{
}

//***************************************************************************
// Get Checksum
//  - changes if one of the files (or the tolerance) has changed, also if
//    a file was removed
//***************************************************************************

unsigned int cRecordingErrors::getChecksum() const
{
   uint64_t sum = tolerance + 1;      // has to be the same on all VDRs of a common folder

   for (const char* name : { "index", "marks", "markad.vps" })
   {
      struct stat sb;
      std::string path = recording.fileName + "/" + name;
      uint64_t modTime = stat(path.c_str(), &sb) == 0 ? sb.st_mtime : 0;

      sum = (sum * 31 + modTime) % 2147483647UL;
   }

   return sum;
}

//***************************************************************************
// Load
//***************************************************************************

int cRecordingErrors::load()
{
   if (loadSpots() != success)
      return fail;

   if (spots.empty())
   {
      source = sUnknown;
      return success;
   }

   if (recording.edited)
      source = sEdited;
   else
   {
      loadMarks();
      loadVps();

      source = !sequences.empty() ? sMarks : vpsStart >= 0 && vpsStop > vpsStart ? sVps : sEpg;
   }

   for (auto& spot : spots)
      spot.cls = classify(spot);

   return success;
}

//***************************************************************************
// Load Spots
//***************************************************************************

int cRecordingErrors::loadSpots()
{
   spots.clear();

#if VDRVERSNUM >= 20702

   const int mergeGap = 10;      // errors in a distance up to 10 seconds are one spot

   // without a readable index file cIndexFile() would start to regenerate it

   std::string path = recording.fileName + "/index";
   struct stat sb;

   if (recording.fps <= 0 || access(path.c_str(), R_OK) != 0 || stat(path.c_str(), &sb) != 0 || !sb.st_size)
      return fail;

   cIndexFile index(recording.fileName.c_str(), false);

   if (!index.Ok())
      return fail;

   length = (index.Last() + 1) / recording.fps;

   const cErrors* errors = index.GetErrors();

   for (int i = 0; i < errors->Size(); i++)
   {
      int second = errors->At(i) / recording.fps;

      if (!spots.empty() && second - spots.back().to <= mergeGap)
         spots.back().to = second;
      else
      {
         Spot spot;
         spot.from = spot.to = second;
         spots.push_back(spot);
      }
   }
#endif

   return success;
}

//***************************************************************************
// Load Marks
//***************************************************************************

void cRecordingErrors::loadMarks()
{
   cMarks marks;

   sequences.clear();
   marks.Load(recording.fileName.c_str(), recording.fps);

   if (!marks.GetNumSequences())
      return;

   for (const cMark* begin = marks.GetNextBegin(); begin; )
   {
      const cMark* end = marks.GetNextEnd(begin);

      sequences.push_back({ int(begin->Position() / recording.fps), end ? int(end->Position() / recording.fps) : INT_MAX });
      begin = end ? marks.GetNextBegin(end) : 0;
   }
}

//***************************************************************************
// Load VPS
//  - markad.vps: 'START: 22.11.2025-23:30:03 902'  (seconds since start of the recording)
//***************************************************************************

void cRecordingErrors::loadVps()
{
   std::string path = recording.fileName + "/markad.vps";
   char line[200+TB];

   vpsStart = vpsStop = -1;

   if (FILE* f = fopen(path.c_str(), "r"))
   {
      while (fgets(line, sizeof(line), f))
      {
         int offset;

         if (sscanf(line, "START: %*s %d", &offset) == 1)
            vpsStart = offset;
         else if (sscanf(line, "STOP: %*s %d", &offset) == 1)
            vpsStop = offset;
      }

      fclose(f);
   }
}

//***************************************************************************
// Classify
//***************************************************************************

char cRecordingErrors::classify(const Spot& spot) const
{
   if (source == sEdited)
      return cBroadcast;

   if (source == sMarks)
   {
      char cls = cAd;

      if (spot.to < sequences.front().from || spot.from > sequences.back().to)
         cls = cOutside;

      for (const auto& sequence : sequences)
         if (touches(spot, sequence.from, sequence.to))
            cls = cBroadcast;

      // the marks may be wrong, don't trust them if they clearly contradict the detected times

      if (vpsStart >= 0 && vpsStop > vpsStart)
      {
         if (cls == cBroadcast && !touches(spot, vpsStart - tolerance, vpsStop + tolerance))
            return cUnsure;

         if (cls == cOutside && spot.from > vpsStart + tolerance && spot.to < vpsStop - tolerance)
            return cUnsure;
      }

      return cls;
   }

   if (source == sVps)
      return touches(spot, vpsStart, vpsStop) ? cBroadcast : cOutside;

   // only the planned times are known

   if (recording.eventEnd <= recording.eventStart)
      return cUnsure;

   // the recording ends before the broadcast -> it was started too late or was interrupted,
   //   the spots are up to this time later than their position

   Spot latest = spot;
   latest.to += std::max(0, recording.eventEnd - length);

   if (!touches(latest, recording.eventStart - tolerance, recording.eventEnd + tolerance))
      return cOutside;

   if (latest.from >= recording.eventStart + tolerance && latest.to <= recording.eventEnd - tolerance)
      return cBroadcast;

   return cUnsure;
}

//***************************************************************************
// Count / To String
//***************************************************************************

int cRecordingErrors::count(Class cls) const
{
   int cnt {0};

   for (const auto& spot : spots)
      if (spot.cls == cls)
         cnt++;

   return cnt;
}

std::string cRecordingErrors::toString(size_t maxLength) const
{
   std::string s;

   for (const auto& spot : spots)
   {
      std::string item = (s.empty() ? "" : " ") + std::to_string(spot.from) + spot.cls;

      if (s.length() + item.length() > maxLength)
         break;

      s += item;
   }

   return s;
}

//***************************************************************************
// Update Recording Errors
//  - the index files are only read if something has changed, limited per call
//    since the first run has to read the files of all recordings with errors
//  - the regular check without a trigger is limited to recent recordings, to
//    not wake up the disks of a NAS each time
//***************************************************************************

int cUpdate::updateRecordingErrors()
{
   const int checkInterval = tmeSecondsPerHour;
   const int maxDuration = 10;

   std::vector<cRecordingErrors::Recording> recordings;
   const time_t startedAt = time(0);
   long tolerance {5};
   long checkDays {14};
   time_t since {0};
   int count {0};

   // still reading the video directory, try again later

   if (recordingsScanActive())
      return done;

   getParameter("epgd", "recErrorTolerance", tolerance);
   getParameter("epgd", "recErrorCheckDays", checkDays);

   if (!recordingErrorsTrigger)
      since = time(0) - checkDays * tmeSecondsPerDay;

   {
      GET_RECORDINGS_READ(vdrRecordings);

      for (const cRecording* rec = vdrRecordings->First(); rec; rec = vdrRecordings->Next(rec))
      {
         const cRecordingInfo* info = rec->Info();

         if (!info || recordingErrorsOf(info) <= 0 || rec->IsPesRecording() || rec->IsInUse() || rec->Start() < since)
            continue;

         cRecordingErrors::Recording r;

         r.fileName = rec->FileName();
         r.start = rec->Start();
         r.fps = rec->FramesPerSecond();
         r.edited = rec->IsEdited();

         if (const cEvent* event = info->GetEvent())
         {
            if (event->StartTime() && event->Duration() > 0)
            {
               r.eventStart = event->StartTime() - rec->Start();
               r.eventEnd = r.eventStart + event->Duration();
            }
         }

         recordings.push_back(r);
      }
   }

   // sorted, to continue behind the last one if the time didn't suffice

   std::sort(recordings.begin(), recordings.end(), [](const cRecordingErrors::Recording& a, const cRecordingErrors::Recording& b)
             { return a.fileName < b.fileName; });

   for (const auto& r : recordings)
   {
      if (r.fileName <= recordingErrorsLast)
         continue;

      md5Buf md5path;
      const char* path = r.fileName.c_str();

      if (!dbConnected() || stopping())
         return fail;

      if (time(0) - startedAt >= maxDuration)
      {
         recordingErrorsTrigger = yes;       // continue with the next loop
         tell(1, "Info: Updated the error spots of %d recordings, continuing later", count);
         return done;
      }

      if (strncmp(path, videoBasePath, strlen(videoBasePath)) == 0)
      {
         path += strlen(videoBasePath);

         if (*path == '/')
            path++;
      }

      createMd5(path, md5path);

      recordingListDb->clear();
      recordingListDb->setValue("MD5PATH", md5path);
      recordingListDb->setValue("STARTTIME", r.start);
      recordingListDb->setValue("OWNER", recordingOwner(recordingStorages.shareOf(path).kind));

      // a recording of a common folder is checked by the VDR which cares about its row

      if (recordingListDb->find() && (!commonFoldersAuto() || recordingListDb->hasValue("VDRUUID", Epg2VdrConfig.uuid)))
      {
         cRecordingErrors errors(r, tolerance * tmeSecondsPerMinute);
         long checksum = errors.getChecksum();

         if (recordingListDb->getIntValue("ERRCHECK") != checksum)
         {
            int loaded = errors.load() == success;

            // read the row again, reading the files may have taken a while

            recordingListDb->reset();

            if (recordingListDb->find())
            {
               recordingListDb->clearChanged();

               if (loaded)
               {
                  char source[1+TB] { errors.getSource() };

                  recordingListDb->setValue("ERRSPOTS", (long)errors.count());
                  recordingListDb->setValue("ERRSPOTSBC", (long)errors.count(cRecordingErrors::cBroadcast));
                  recordingListDb->setValue("ERRINFO", errors.toString(recordingListDb->getField("ERRINFO")->getSize()).c_str());
                  recordingListDb->setValue("ERRSOURCE", source);
                  recordingListDb->setValue("ERRCHECK", checksum);
                  recordingListDb->update();
                  count++;

                  tell(2, "Info: '%s' has %d error spots, %d within the broadcast [%s]", r.fileName.c_str(), errors.count(),
                       errors.count(cRecordingErrors::cBroadcast), source);
               }

               else if (recordingListDb->getValue("ERRSOURCE")->isNull() || recordingListDb->hasValue("ERRSOURCE", "N"))
               {
                  // not readable, try again with the next check

                  recordingListDb->setValue("ERRSOURCE", "-");
                  recordingListDb->update();
               }
            }
         }
      }

      recordingListDb->reset();
      recordingErrorsLast = r.fileName;
   }

   recordingErrorsLast.clear();
   recordingErrorsTrigger = no;
   recordingErrorsCheckAt = time(0) + checkInterval;

   if (count)
      tell(1, "Info: Updated the error spots of %d recordings", count);

   return done;
}
