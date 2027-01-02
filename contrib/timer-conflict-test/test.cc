/*
 * test.cc - standalone test of the timer conflicts of epghttpd (without VDR and database)
 *
 * See the README file for copyright information
 *
 */

#include <stdarg.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "conflicts.h"
#include "conflictclient.h"

static int passed {0};
static int failed {0};

static void check(const char* name, bool ok)
{
   ok ? passed++ : failed++;
   printf("%s - %s\n", ok ? "ok  " : "FAIL", name);
}

static std::string sample;
static std::string logged;              // all messages

void tell(int, const char* format, ...)
{
   char buf[1000];
   va_list ap;

   va_start(ap, format);
   vsnprintf(buf, sizeof(buf), format, ap);
   va_end(ap);

   logged += std::string(buf) + "\n";
}

static bool rejects(const std::string& json)
{
   TimerConflicts conflicts(1);              // must be cleared

   return parseConflicts(json.c_str(), conflicts) == fail && conflicts.empty();
}

// one conflict with the timers 1 and 2, one option for timer 1

static std::string conflictJson(const char* proposal, const char* kind = "devices", const char* optionTimer = "1",
                                const char* fits = "true", const char* reason = "")
{
   return std::string("{\"conflicts\":[{\"vdruuid\":\"A\",\"start\":100,\"kind\":\"") + kind + "\",\"proposal\":" + proposal + ","
      "\"timers\":[{\"id\":1,\"channelid\":\"c\",\"file\":\"one\",\"start\":90,\"end\":200},{\"id\":2,\"channelid\":\"d\",\"file\":\"two\",\"start\":100,\"end\":200}],"
      "\"options\":[{\"id\":" + optionTimer + ",\"vdruuid\":\"B\",\"vdrname\":\"b\",\"fits\":" + fits + ",\"reason\":\"" + reason + "\",\"wakeup\":true,\"solves\":true,"
      "\"conflicting\":[{\"id\":9,\"channelid\":\"e\",\"file\":\"nine\",\"start\":1,\"end\":2}]}]}]}";
}

static TimerConflict conflict(const char* vdr, time_t start, std::initializer_list<long> ids)
{
   TimerConflict c;

   c.vdrUuid = vdr;
   c.start = start;

   for (long id : ids)
   {
      TimerConflict::Timer t;
      t.id = id;
      c.timers.push_back(t);
   }

   return c;
}

static void testParse()
{
   TimerConflicts c;

   check("sample is parsed", parseConflicts(sample.c_str(), c) == success && c.size() == 3);

   if (c.size() == 3)
   {
      check("start, VDR and kind", c[0].start == 1798398000 && c[0].vdrUuid == "UUID-SERVER" && !c[0].liveTuner);
      check("timers", c[0].timers.size() == 3 && c[0].timers[2].id == 12730 && c[0].timers[2].channelId == "S19.2E-1-1019-10301"
            && c[0].timers[2].file == "Tatort~Wien~Eisner und Fellner~2026x30 - 1352. Dann sind wir Helden"
            && c[0].timers[2].start == 1798398000 && c[0].timers[2].end == 1798405200);
      check("proposal belongs to its timer", c[0].proposalFor(12730) && c[0].proposalFor(12730)->vdrName == "yavdrbox"
            && c[0].proposalFor(12730)->vdrUuid == "UUID-YAVDR");
      check("no proposal for the other timers", !c[0].proposalFor(13419) && !c[0].proposalFor(13420));
      check("options of one timer", c[0].optionsFor(13419).size() == 2 && c[0].optionsFor(13419)[1].vdrName == "vdrslz"
            && c[0].optionsFor(13419)[1].wakeup && !c[0].optionsFor(13419)[1].solves);
   }

   check("no conflicts", parseConflicts("{\"conflicts\": []}", c) == success && c.empty());

   check("empty answer rejected", rejects(""));
   check("null rejected", parseConflicts(nullptr, c) == fail);
   check("html rejected", rejects("<html><body>502</body></html>"));
   check("object without conflicts rejected", rejects("{}"));
   check("array rejected", rejects("[]"));
   check("conflicts of a wrong type rejected", rejects("{\"conflicts\": 1}"));
   check("conflict of a wrong type rejected", rejects("{\"conflicts\": [1]}"));
   check("conflict without timers rejected", rejects("{\"conflicts\": [{\"vdruuid\":\"A\",\"start\":1}]}"));
   check("truncated answer rejected", rejects(sample.substr(0, sample.size() / 2)));

   check("valid proposal", parseConflicts(conflictJson("0").c_str(), c) == success && c[0].proposal == 0);
   check("proposal out of range", parseConflicts(conflictJson("99").c_str(), c) == success && c.size() == 1 && c[0].proposal == na);
   check("negative proposal", parseConflicts(conflictJson("-5").c_str(), c) == success && c[0].proposal == na);
   check("proposal of a timer which isn't part of the conflict",
         parseConflicts(conflictJson("0", "devices", "7").c_str(), c) == success && c[0].proposal == na && c[0].timers.size() == 2);
   check("proposal which doesn't fit", parseConflicts(conflictJson("0", "devices", "1", "false").c_str(), c) == success && c[0].proposal == na);
   check("live tuner", parseConflicts(conflictJson("0", "livetuner").c_str(), c) == success && c[0].liveTuner);
   check("timers of the reason", parseConflicts(conflictJson("-1", "devices", "1", "false", "conflict").c_str(), c) == success
         && c[0].options[0].reason == "conflict" && c[0].options[0].conflicting.size() == 1 && c[0].options[0].conflicting[0].file == "nine");
}

static void testOptionsOrder()
{
   TimerConflict c = conflict("A", 1, {1});

   for (int i = 0; i < 4; i++)
   {
      TimerConflict::Option o;
      o.timerId = i == 3 ? 2 : 1;
      o.vdrName = std::string(1, 'a' + i);
      o.fits = i == 1 || i == 2;
      c.options.push_back(o);
   }

   auto o = c.optionsFor(1);

   check("fitting options first, order kept", o.size() == 3 && o[0].vdrName == "b" && o[1].vdrName == "c" && o[2].vdrName == "a");
}

static void testRemoveContained()
{
   TimerConflicts c { conflict("A", 5, {1,2,3}), conflict("A", 3, {1,2}) };
   removeContained(c);
   check("part of a larger conflict removed", c.size() == 1 && c[0].timers.size() == 3);

   c = { conflict("A", 5, {1,2,3}), conflict("B", 3, {1,2}) };
   removeContained(c);
   check("other VDR kept, sorted by start", c.size() == 2 && c[0].vdrUuid == "B");

   c = { conflict("A", 5, {1,2}), conflict("A", 5, {2,1}) };
   removeContained(c);
   check("one of two equal ones kept", c.size() == 1);

   c = { conflict("A", 7, {1,2}), conflict("A", 5, {2,3}) };
   removeContained(c);
   check("overlapping ones kept, sorted by start", c.size() == 2 && c[0].start == 5);

   parseConflicts(sample.c_str(), c);
   removeContained(c);
   check("sample keeps its three conflicts", c.size() == 3);
}

static void testUpcoming()
{
   TimerConflicts c { conflict("a-b", 100, {1,2}), conflict("A-B", 101, {1,3}), conflict("X", 200, {4,5}), conflict("A-B", 300, {1,2}) };
   TimerConflicts u = upcomingConflicts(c, "A-B", 100);

   check("only upcoming ones of the VDR", u.size() == 2 && u[0].start == 101 && u[1].start == 300);
   check("UUID compared case insensitive", upcomingConflicts(c, "A-B", 99).size() == 3);

   check("conflict of a timer, the earliest upcoming", conflictOfTimer(c, 1, 100) == &c[1]);
   check("conflict of a timer at an other VDR", conflictOfTimer(c, 5, 100) == &c[2]);
   check("no conflict of the timer", !conflictOfTimer(c, 9, 100));
   check("only past conflicts", !conflictOfTimer(c, 3, 101));

   TimerConflicts d { conflict("A", 300, {1}), conflict("A", 200, {1}) };
   check("earliest of unsorted ones", conflictOfTimer(d, 1, 0) == &d[1]);
}

static void testMoving()
{
   TimerConflicts c;
   std::string json = conflictJson("-1");

   json.insert(json.find("\"options\""), "\"moving\":[{\"id\":1,\"vdruuid\":\"B\",\"vdrname\":\"b\"}],");

   check("moving is parsed", parseConflicts(json.c_str(), c) == success && c.size() == 1 && c[0].moving.size() == 1
         && c[0].movingFor(1) && c[0].movingFor(1)->vdrUuid == "B" && c[0].movingFor(1)->vdrName == "b" && !c[0].movingFor(2));
   check("moving conflict stays in the list", c.size() == 1 && c[0].timers.size() == 2);
   check("moving conflict isn't reported", upcomingConflicts(c, "A", 0).empty() && !conflictOfTimer(c, 1, 0) && !conflictOfTimer(c, 2, 0));
   check("without moving (older epghttpd)", parseConflicts(conflictJson("0").c_str(), c) == success && c[0].moving.empty()
         && upcomingConflicts(c, "A", 0).size() == 1 && conflictOfTimer(c, 2, 0));

   json = conflictJson("-1");
   json.insert(json.find("\"options\""), "\"moving\":[],");
   check("empty moving is reported", parseConflicts(json.c_str(), c) == success && upcomingConflicts(c, "A", 0).size() == 1);

   TimerConflict m = conflict("A", 1, {1,2,3});
   m.moving = { {1, "B", "b"}, {2, "C", "c"}, {3, "B", "b"} };
   check("target VDRs, each once", m.movingTo() == "b, c" && conflict("A", 1, {1}).movingTo().empty());

   // another conflict of the timer is still reported

   TimerConflicts d { conflict("A", 100, {1,2}), conflict("A", 200, {2,3}) };
   d[0].moving = { {1, "B", "b"} };
   check("later conflict is reported", conflictOfTimer(d, 2, 0) == &d[1] && upcomingConflicts(d, "A", 0).size() == 1);
}

static void testState()
{
   typedef cConflictCheckState S;
   S s;

   check("reported at the third failure", s.result(false, false) == S::crNone && s.result(false, false) == S::crNone && s.result(false, false) == S::crUnreachable);
   check("reported only once", s.result(false, false) == S::crNone && s.result(false, false) == S::crNone);
   check("success without conflicts", s.result(true, false) == S::crNone);
   check("reported again after a success", s.result(false, false) == S::crNone && s.result(false, false) == S::crNone && s.result(false, false) == S::crUnreachable);
   check("conflicts reported each time", s.result(true, true) == S::crConflicts && s.result(true, true) == S::crConflicts);

   S t;
   t.result(false, false); t.result(false, false); t.result(true, false);
   check("failures not in a row", t.result(false, false) == S::crNone && t.result(false, false) == S::crNone);
}

// fetch, returns the duration in ms

static int fetchMs(const std::string& url, const char* token, cConflictClient::Result& result, TimerConflicts& c, int abortAfterMs = 0)
{
   auto start = std::chrono::steady_clock::now();
   auto ms = [&start]() { return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(); };

   cConflictClient::setAccess(url.c_str(), token);
   c.assign(1, TimerConflict());

   if (abortAfterMs)
      result = cConflictClient().fetch(c, [&]() { return ms() > abortAfterMs; });
   else
      result = cConflictClient().fetch(c);

   return ms();
}

static void testClient(const std::string& server)
{
   typedef cConflictClient C;
   C::Result r;
   TimerConflicts c(1);

   check("no address yet", C().fetch(c) == C::crNotSupported && c.empty());
   fetchMs("", "x", r, c);
   check("empty address", r == C::crNotSupported && c.empty());
   C::setAccess(nullptr, nullptr);
   check("address removed", C().fetch(c) == C::crNotSupported);

   fetchMs(server + "/ok", "right-token", r, c);
   check("conflicts fetched", r == C::crOk && c.size() == 3);
   fetchMs(server + "/ok/", "right-token", r, c);
   check("address with trailing slash", r == C::crOk && c.size() == 3);
   fetchMs(server + "/ok", "secret-wrong", r, c);
   check("wrong token", r == C::crNotReachable && c.empty());
   fetchMs(server + "/ok", "", r, c);
   check("without token", r == C::crNotReachable && c.empty());

   for (const char* mode : { "/err", "/html", "/redirect", "/big" })
   {
      fetchMs(server + mode, "right-token", r, c);
      check(mode, r == C::crNotReachable && c.empty());
   }

   fetchMs("http://127.0.0.1:1", "right-token", r, c);
   check("nobody listens", r == C::crNotReachable && c.empty());

   int ms = fetchMs(server + "/hang", "right-token", r, c);
   check("no answer, 3 seconds", r == C::crNotReachable && ms > 2500 && ms < 3500);
   ms = fetchMs(server + "/slow", "right-token", r, c);
   check("slow answer, 3 seconds", r == C::crNotReachable && ms > 2500 && ms < 3500);
   ms = fetchMs("http://10.255.255.1:9999", "right-token", r, c);
   check("no connection, 1 second", r == C::crNotReachable && ms < 1500);
   ms = fetchMs(server + "/hang", "right-token", r, c, 500);
   check("aborted", r == C::crNotReachable && ms < 2000);

   check("failures logged", logged.find("127.0.0.1:1") != std::string::npos);
   check("token never logged", logged.find("right-token") == std::string::npos && logged.find("secret-wrong") == std::string::npos);
}

int main(int argc, char** argv)
{
   std::ifstream in(argc > 1 ? argv[1] : "conflicts.json");
   sample.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());

   testParse();
   testOptionsOrder();
   testRemoveContained();
   testUpcoming();
   testMoving();
   testState();

   if (argc > 2)
      testClient(argv[2]);

   printf("%d passed, %d failed\n", passed, failed);

   return failed ? 1 : 0;
}
