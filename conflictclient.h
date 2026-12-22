/*
 * conflictclient.h: Request the timer conflicts of epghttpd
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#pragma once

#include <functional>
#include <mutex>
#include <string>

#include "conflicts.h"

//***************************************************************************
// Conflict Client
//  - address and token are published by epghttpd at the parameters table, the
//    update thread hands them over
//  - fetch() needs at most 3 seconds, don't hold any lock of VDR meanwhile
//***************************************************************************

class cConflictClient
{
   public:

      enum Result
      {
         crOk,
         crNotSupported,      // no address at the database, epghttpd is too old
         crNotReachable       // or no usable answer
      };

      static void setAccess(const char* url, const char* token);

      Result fetch(TimerConflicts& conflicts, std::function<bool()> aborted = nullptr);

   private:

      static std::mutex mutex;
      static std::string baseUrl;
      static std::string accessToken;
};
