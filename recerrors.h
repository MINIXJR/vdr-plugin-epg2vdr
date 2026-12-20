/*
 * recerrors.h: EPG2VDR plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#ifndef __EPG2VDR_RECERRORS_H
#define __EPG2VDR_RECERRORS_H

#include <string>
#include <vector>

#include <vdr/recording.h>

//***************************************************************************
// Class Recording Errors
//  - damaged parts of a recording as marked by VDR (>= 2.7.2) in the index file,
//    and whether they are within the broadcast
//***************************************************************************

class cRecordingErrors
{
   public:

      enum Class
      {
         cBroadcast = 'B',    // within the broadcast
         cAd        = 'A',    // between the cutting marks (advertising)
         cOutside   = 'O',    // before or after the broadcast
         cUnsure    = 'U'     // near the planned start or end, or the sources contradict
      };

      enum Source
      {
         sMarks     = 'M',    // cutting marks (e.g. of markad)
         sVps       = 'V',    // start and stop of the broadcast as detected by markad
         sEpg       = 'E',    // planned times
         sEdited    = 'C',    // cut recording, contains only the broadcast
         sNone      = 'N',    // no errors
         sUnknown   = '-'     // errors counted, but not marked in the index file
      };

      struct Spot
      {
         int from {0};        // seconds since start of the recording
         int to {0};
         char cls {cUnsure};
      };

      struct Recording        // copied while the recordings are locked
      {
         std::string fileName;
         time_t start {0};
         double fps {0};
         bool edited {false};
         int eventStart {0};  // seconds since start of the recording
         int eventEnd {0};    //   0 -> unknown
      };

      explicit cRecordingErrors(const Recording& aRecording, int aTolerance);

      unsigned int getChecksum() const;
      int load();             // fail -> index file not (yet) readable

      int count() const                       { return spots.size(); }
      int count(Class cls) const;
      char getSource() const                  { return source; }
      std::string toString(size_t maxLength) const;

   private:

      struct Range { int from; int to; };

      static bool touches(const Spot& spot, int from, int to)   { return spot.to >= from && spot.from <= to; }
      int loadSpots();
      void loadMarks();
      void loadVps();
      char classify(const Spot& spot) const;

      Recording recording;
      int tolerance {0};      // seconds
      char source {sUnknown};
      std::vector<Spot> spots;
      std::vector<Range> sequences;
      int length {0};         // seconds
      int vpsStart {-1};
      int vpsStop {-1};
};

int recordingErrorsOf(const cRecordingInfo* info);
int doneIdOf(const cRecordingInfo* info);

#endif // __EPG2VDR_RECERRORS_H
