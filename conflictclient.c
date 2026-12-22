/*
 * conflictclient.c: Request the timer conflicts of epghttpd
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#include <curl/curl.h>

#include "conflictclient.h"

std::mutex cConflictClient::mutex;
std::string cConflictClient::baseUrl;
std::string cConflictClient::accessToken;

static const size_t maxAnswerSize {4 * 1024 * 1024};

//***************************************************************************
// Curl Callbacks
//***************************************************************************

static size_t appendAnswer(char* data, size_t size, size_t count, void* userData)
{
   std::string* answer = (std::string*)userData;

   if (answer->size() + size * count > maxAnswerSize)
      return 0;                                         // -> error

   answer->append(data, size * count);

   return size * count;
}

static int checkAborted(void* userData, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
   const std::function<bool()>* aborted = (const std::function<bool()>*)userData;

   return *aborted && (*aborted)();
}

//***************************************************************************
// Set Access
//***************************************************************************

void cConflictClient::setAccess(const char* url, const char* token)
{
   std::lock_guard<std::mutex> lock(mutex);

   baseUrl = url ? url : "";
   accessToken = token ? token : "";

   while (!baseUrl.empty() && baseUrl.back() == '/')
      baseUrl.pop_back();
}

//***************************************************************************
// Fetch
//***************************************************************************

cConflictClient::Result cConflictClient::fetch(TimerConflicts& conflicts, std::function<bool()> aborted)
{
   std::string url;
   std::string header;
   std::string answer;
   long status {0};

   conflicts.clear();

   {
      std::lock_guard<std::mutex> lock(mutex);

      if (baseUrl.empty())
         return crNotSupported;

      url = baseUrl + "/data/timerconflicts";
      header = "X-Epg2vdr-Token: " + accessToken;
   }

   CURL* handle = curl_easy_init();

   if (!handle)
      return crNotReachable;

   struct curl_slist* headers = curl_slist_append(nullptr, header.c_str());

   curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
   curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
   curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT_MS, 1000L);
   curl_easy_setopt(handle, CURLOPT_TIMEOUT_MS, 3000L);
   curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);             // used by threads
   curl_easy_setopt(handle, CURLOPT_PROXY, "");                // ignore the environment
   curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L);
   curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 0L);       // usually a self-signed certificate
   curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 0L);
   curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, appendAnswer);
   curl_easy_setopt(handle, CURLOPT_WRITEDATA, &answer);
   curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
   curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, checkAborted);
   curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &aborted);

   CURLcode res = curl_easy_perform(handle);

   curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
   curl_easy_cleanup(handle);
   curl_slist_free_all(headers);

   if (res != CURLE_OK)
   {
      tell(1, "Requesting '%s' failed, %s", url.c_str(), curl_easy_strerror(res));
      return crNotReachable;
   }

   if (status != 200)
   {
      tell(1, "Requesting '%s' failed, HTTP status %ld", url.c_str(), status);
      return crNotReachable;
   }

   if (parseConflicts(answer.c_str(), conflicts) != success)
   {
      tell(1, "Requesting '%s' failed, unexpected answer", url.c_str());
      return crNotReachable;
   }

   return crOk;
}
