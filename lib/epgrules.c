/*
 * epgrules.c
 *
 * See the README file for copyright information
 *
 */

#include <string.h>
#include <stdlib.h>

#include <sstream>

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include "epgrules.h"

// limit of the effort of a single match, the event keeps its data if it's exceeded

const uint32_t ruleMatchLimit {100000};

// PCRE2 counts this limit for each start position -> also limit the time. A rule is switched off (until the next
//   set) if it took more than the time in total and per event on average, usual are some µs per event

const uint64_t ruleMaxTime {1000000};            // [µs]
const uint64_t ruleMaxTimePerEvent {200};        // [µs]

//  - only over the last events, else cheap ones hide the expensive ones in a VDR running for weeks

const uint64_t ruleTimeWindow {10000};           // [events]

//  - a few very slow events are enough, epg2vdr applies the rules while it blocks the EPG of the VDR

const uint64_t ruleSlowEvent {20000};            // [µs]
const int ruleMaxSlowEvents {3};

const int maxRating {99};

static const char* brokenText = "Das Muster zerlegt Umlaute oder Sonderzeichen, der Schalter 'u' fehlt";

const size_t maxRuleName {100};

// placeholder in the patterns: title of the event as left by the rules before, taken literally

static const std::string titleMark = "{title}";

// named groups in the order they are applied

enum RuleGroup
{
   rgATitle, rgPTitle, rgTitle,
   rgAShortText, rgPShortText, rgShortText,
   rgADescription, rgPDescription, rgDescription,
   rgRating, rgGenre, rgCountry, rgYear,

   rgCount
};

static const char* ruleGroups[rgCount] =
{
   "atitle", "ptitle", "title",
   "ashorttext", "pshorttext", "shorttext",
   "adescription", "pdescription", "description",
   "rating", "genre", "country", "year"
};

typedef std::shared_ptr<pcre2_code> Code;
typedef std::shared_ptr<pcre2_match_data> MatchData;

// pattern with the placeholder, compiled again for each title

struct TitlePattern
{
   std::string text;             // empty if the placeholder isn't used
   uint32_t options {0};
   std::string title;            // the one it's compiled for
};

struct cEpgRules::Compiled
{
   cEpgRule rule;
   std::set<std::string> sources;
   std::set<std::string> channels;
   std::set<std::string> fields;
   Code re;
   Code cond;
   TitlePattern reTitle;
   TitlePattern condTitle;
   MatchData match;
   MatchData condMatch;
   std::shared_ptr<pcre2_match_context> context;
   bool global {false};
   int content {0};
   int groups[rgCount] {};       // number of the named group, 0 if not used
   bool warned {false};
   bool off {false};
   uint64_t time {0};            // [µs]
   uint64_t events {0};
   int slow {0};                 // number of very slow events

   bool isFor(const std::string& source) const           // 'extern': all but the events of the broadcasters
   { return sources.count(source) || (source != "vdr" && sources.count("extern")); }
};

//***************************************************************************
// Helper
//***************************************************************************

static std::set<std::string> toSet(const std::string& list)
{
   std::set<std::string> result;
   std::stringstream in(list);
   std::string s;

   while (std::getline(in, s, ','))
   {
      size_t from = s.find_first_not_of(" \t");

      if (from != std::string::npos)
         result.insert(s.substr(from, s.find_last_not_of(" \t") - from + 1));
   }

   return result;
}

// false if a rule without 'u' has left a part of a character, the database refuses such a text

static bool isUtf8(const std::string& s)
{
   for (size_t i = 0; i < s.length(); )
   {
      const unsigned char c = s[i++];
      int follow = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;

      if (follow < 0)
         return false;

      for (; follow; follow--)
         if (i >= s.length() || ((unsigned char)s[i++] & 0xC0) != 0x80)
            return false;
   }

   return true;
}

// used time of the CPU, isn't affected by the load of the computer

static uint64_t cpuTime()
{
   timespec t {};
   clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
   return t.tv_sec * 1000000ull + t.tv_nsec / 1000;
}

static std::string* fieldOf(cEpgRuleEvent& event, const std::string& field)
{
   return field == "title" ? &event.title
      : field == "shorttext" ? &event.shortText
      : field == "description" ? &event.description : nullptr;
}

static std::string errorText(int code)
{
   PCRE2_UCHAR text[256] {};
   pcre2_get_error_message(code, text, sizeof(text));
   return (const char*)text;
}

static bool parseFlags(const std::string& flags, uint32_t& options, bool& global, std::string& error)
{
   options = 0;                  // without 'u' it works on bytes, as epgfixer does (e.g. for \xc2\xa0)
   global = false;

   for (char c : flags)
   {
      switch (c)
      {
         case 'g': global = true;                         break;
         case 'i': options |= PCRE2_CASELESS;             break;
         case 'm': options |= PCRE2_MULTILINE;            break;
         case 's': options |= PCRE2_DOTALL;               break;
         case 'u': options |= PCRE2_UTF | PCRE2_UCP;      break;
         case 'x': options |= PCRE2_EXTENDED;             break;
         case 'X': options |= PCRE2_EXTENDED_MORE;        break;

         default:
            error = std::string("Unbekannter Schalter '") + c + "'";
            return false;
      }
   }

   return true;
}

static Code compilePattern(const std::string& pattern, uint32_t options, std::string& error)
{
   int code {0};
   PCRE2_SIZE offset {0};
   pcre2_code* re = pcre2_compile((PCRE2_SPTR)pattern.c_str(), pattern.length(), options, &code, &offset, nullptr);

   if (!re)
   {
      error = errorText(code) + " (Position " + std::to_string(offset) + ")";
      return nullptr;
   }

   return Code(re, pcre2_code_free);
}

// insert a title into the pattern, false if there is no placeholder
//  - \{title} is text, \k{title} and \g{title} are references to the group 'title'
//  - without UTF each byte is a character of its own, some >= 0x80 are ignored by the flag 'x' if not escaped

static bool withTitle(const std::string& pattern, uint32_t options, const std::string& title, std::string& result)
{
   const bool utf = options & PCRE2_UTF;
   std::string text = "(?:";
   bool found {false};

   for (unsigned char c : title)
   {
      if (c < 0x80 ? !isalnum(c) : (!utf || c >= 0xC0))
         text += '\\';

      text += c;
   }

   text += ")";
   result.clear();

   for (size_t i = 0; i < pattern.length(); )
   {
      size_t len {1};

      if (pattern[i] == '\\')
      {
         const bool reference = i + 1 < pattern.length() && strchr("kg", pattern[i+1]);
         len = reference && pattern.compare(i + 2, titleMark.length(), titleMark) == 0 ? 2 + titleMark.length() : 2;
      }
      else if (pattern.compare(i, titleMark.length(), titleMark) == 0)
      {
         result += text;
         i += titleMark.length();
         found = true;
         continue;
      }

      result += pattern.substr(i, len);
      i += len;
   }

   return found;
}

// compile a pattern of a rule, with the placeholder at first only to check it

static Code compileRule(const std::string& pattern, uint32_t options, TitlePattern& title, std::string& error)
{
   std::string text;

   if (withTitle(pattern, options, "x", text))
   {
      title.text = pattern;
      title.options = options;
      title.title = "x";
   }

   return compilePattern(text, options, error);
}

// the special group (?<content:16>) of the epgfixer isn't valid for PCRE2, take the value and remove it

static int extractContent(std::string& pattern)
{
   static const std::string marker = "(?<content:";
   size_t from = pattern.find(marker);

   if (from == std::string::npos)
      return 0;

   size_t to = pattern.find(">)", from);

   if (to == std::string::npos)
      return 0;

   int value = atoi(pattern.c_str() + from + marker.length());

   if (value <= 0 || value > 0xFF)
      return 0;

   pattern.erase(from, to + 2 - from);
   return value;
}

// PCRE2 checks the groups used by the replacement only on a match

static bool checkReplacement(const std::string& text, const pcre2_code* re, std::string& error)
{
   uint32_t count {0};
   pcre2_pattern_info(re, PCRE2_INFO_CAPTURECOUNT, &count);

   for (size_t i = 0; i < text.length(); i++)
   {
      if (text[i] == '\\')
      {
         if (++i >= text.length())
         {
            error = "Die Ersetzung endet mit '\\'";
            return false;
         }

         continue;
      }

      if (text[i] != '$')
         continue;

      if (i + 1 < text.length() && text[i+1] == '$')
      {
         i++;
         continue;
      }

      size_t from = i + 1;

      if (from < text.length() && text[from] == '{')
         from++;

      size_t to = from;

      if (to < text.length() && isdigit((unsigned char)text[to]))
         while (to < text.length() && isdigit((unsigned char)text[to]))
            to++;
      else
         while (to < text.length() && (isalnum((unsigned char)text[to]) || text[to] == '_'))
            to++;

      std::string group = text.substr(from, to - from);

      bool known = !group.empty() && (isdigit((unsigned char)group[0])
                                      ? group.length() < 6 && (uint32_t)atoi(group.c_str()) <= count
                                      : pcre2_substring_number_from_name(re, (PCRE2_SPTR)group.c_str()) > 0);

      if (!known)
      {
         error = "Die Ersetzung benutzt die unbekannte Gruppe '$" + group + "'";
         return false;
      }

      i = to - 1;
   }

   return true;
}

//***************************************************************************
// Compile
//***************************************************************************

std::shared_ptr<cEpgRules::Compiled> cEpgRules::compile(const cEpgRule& rule, std::string& error)
{
   auto c = std::make_shared<Compiled>();
   cEpgRuleEvent dummy;
   uint32_t options {0};
   uint32_t condOptions {0};
   bool condGlobal {false};

   error.clear();

   c->fields = toSet(rule.field);

   for (const auto& field : c->fields)
   {
      if (error.empty() && !fieldOf(dummy, field))
         error = "Unbekanntes Feld '" + field + "'";
   }

   if (!error.empty())
      return nullptr;

   if (c->fields.empty())
      error = "Die Regel hat kein Feld";
   else if (c->fields.size() > 1 && !rule.substitute)
      error = "Benannte Gruppen können nur aus einem Feld übernommen werden";
   else if (rule.pattern.empty())
      error = "Das Muster ist leer";
   else if (!rule.condField.empty() && !fieldOf(dummy, rule.condField))
      error = "Unbekanntes Feld '" + rule.condField + "' in der Bedingung";
   else if (rule.condField.empty() != rule.condPattern.empty())
      error = "Die Bedingung braucht ein Feld und ein Muster";

   if (!error.empty())
      return nullptr;

   if (!parseFlags(rule.flags, options, c->global, error) || !parseFlags(rule.condFlags, condOptions, condGlobal, error))
      return nullptr;

   c->rule = rule;
   c->sources = toSet(rule.sources);
   c->channels = toSet(rule.channels);

   std::string pattern = rule.pattern;

   if (!rule.substitute)
      c->content = extractContent(pattern);

   if (!(c->re = compileRule(pattern, options, c->reTitle, error)))
      return nullptr;

   if (!rule.condPattern.empty() && !(c->cond = compileRule(rule.condPattern, condOptions, c->condTitle, error)))
   {
      error = "Bedingung: " + error;
      return nullptr;
   }

   if (rule.substitute)
   {
      if (!checkReplacement(rule.replacement, c->re.get(), error))
         return nullptr;
   }
   else
   {
      bool used = c->content > 0;

      for (int g = 0; g < rgCount; g++)
      {
         int n = pcre2_substring_number_from_name(c->re.get(), (PCRE2_SPTR)ruleGroups[g]);
         c->groups[g] = n > 0 ? n : 0;
         used = used || n > 0;
      }

      if (!used)
      {
         error = "Das Muster enthält keine benannte Gruppe wie (?<title>...)";
         return nullptr;
      }
   }

   c->match = MatchData(pcre2_match_data_create_from_pattern(c->re.get(), nullptr), pcre2_match_data_free);

   if (c->cond)
      c->condMatch = MatchData(pcre2_match_data_create_from_pattern(c->cond.get(), nullptr), pcre2_match_data_free);

   c->context = std::shared_ptr<pcre2_match_context>(pcre2_match_context_create(nullptr), pcre2_match_context_free);
   pcre2_set_match_limit(c->context.get(), ruleMatchLimit);
   pcre2_set_depth_limit(c->context.get(), ruleMatchLimit);

   return c;
}

int cEpgRules::check(const cEpgRule& rule, std::string& error)
{
   return compile(rule, error) ? success : fail;
}

//***************************************************************************
// Set
//***************************************************************************

int cEpgRules::set(const std::vector<cEpgRule>& list, std::vector<std::string>& errors)
{
   int status {success};

   rules.clear();
   warnings.clear();
   expensive.clear();
   reported = 0;

   for (const auto& rule : list)
   {
      std::string error;

      if (!rule.active)
         continue;

      if (auto c = compile(rule, error))
         rules.push_back(c);
      else
      {
         errors.push_back("'" + rule.name + "': " + error);
         status = fail;
      }
   }

   return status;
}

//***************************************************************************
// Has Source
//***************************************************************************

bool cEpgRules::hasSource(const std::string& source) const
{
   for (const auto& rule : rules)
   {
      if (rule->isFor(source))
         return true;
   }

   return false;
}

//***************************************************************************
// Failed - note the first problem of each rule
//***************************************************************************

bool cEpgRules::failed(Compiled& rule, int code)
{
   return code == PCRE2_ERROR_NOMATCH ? false : failed(rule, errorText(code));
}

bool cEpgRules::failed(Compiled& rule, const std::string& text)
{
   if (!rule.warned)
      warnings.push_back("'" + rule.rule.name + "': " + text);

   rule.warned = true;
   return false;
}

std::vector<std::string> cEpgRules::takeWarnings()
{
   std::vector<std::string> result;
   result.swap(warnings);
   result.insert(result.end(), expensive.begin() + reported, expensive.end());
   reported = expensive.size();
   return result;
}

//***************************************************************************
// Apply
//***************************************************************************

int cEpgRules::apply(cEpgRuleEvent& event, std::set<long>* used)
{
   const std::string title = event.title;
   const std::string shortText = event.shortText;
   const std::string description = event.description;

   for (auto& rule : rules)
   {
      if (!event.source.empty() && !rule->isFor(event.source))
         continue;

      if (!rule->channels.empty() && !rule->channels.count(event.channelId))
         continue;

      if (rule->off)
         continue;

      const uint64_t start = cpuTime();

      if (applyRule(*rule, event) && used)
         used->insert(rule->rule.id);

      const uint64_t duration = cpuTime() - start;

      rule->time += duration;
      rule->events++;
      rule->slow += duration > ruleSlowEvent;

      if (rule->slow >= ruleMaxSlowEvents || (rule->time > ruleMaxTime && rule->time / rule->events > ruleMaxTimePerEvent))
      {
         rule->off = true;
         expensive.push_back("'" + rule->rule.name + "': Das Muster ist zu aufwendig ("
                             + std::to_string(rule->time / rule->events / 1000.0).substr(0, 5) + " ms je Sendung), die Regel ist abgeschaltet");
      }
      else if (rule->events >= ruleTimeWindow)
      {
         rule->time /= 2;
         rule->events /= 2;
      }
   }

   return (event.title != title ? rfTitle : 0)
      | (event.shortText != shortText ? rfShortText : 0)
      | (event.description != description ? rfDescription : 0);
}

static void setRating(int& rating, const std::string& value)
{
   const long r = strtol(value.c_str(), nullptr, 10);

   if (r >= 0 && r <= maxRating)
      rating = r;
}

//***************************************************************************
// Set Title - compile the patterns with the placeholder for the title of the event,
//   false if the rule can't be applied (event without title)
//***************************************************************************

bool cEpgRules::setTitle(Compiled& rule, const std::string& title)
{
   auto set = [&](TitlePattern& pattern, Code& re)
   {
      if (pattern.text.empty() || pattern.title == title)
         return true;

      if (title.empty())
         return false;

      std::string error;
      std::string text;
      withTitle(pattern.text, pattern.options, title, text);
      Code code = compilePattern(text, pattern.options, error);

      if (!code)
         return failed(rule, error);

      re = code;
      pattern.title = title;
      return true;
   };

   return set(rule.condTitle, rule.cond) && set(rule.reTitle, rule.re);
}

//***************************************************************************
// Substitute - replace the match in a field, true if it was changed
//***************************************************************************

bool cEpgRules::substitute(Compiled& rule, const cEpgRuleEvent& event, std::string& subject)
{
   const uint32_t options = PCRE2_SUBSTITUTE_EXTENDED | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH | (rule.global ? PCRE2_SUBSTITUTE_GLOBAL : 0);
   std::string out(subject.length() * 2 + 256, 0);
   int rc {PCRE2_ERROR_NOMEMORY};

   for (int i = 0; i < 2 && rc == PCRE2_ERROR_NOMEMORY; i++)
   {
      PCRE2_SIZE size = out.length();

      rc = pcre2_substitute(rule.re.get(), (PCRE2_SPTR)subject.c_str(), subject.length(), 0, options, rule.match.get(),
                            rule.context.get(), (PCRE2_SPTR)rule.rule.replacement.c_str(), rule.rule.replacement.length(),
                            (PCRE2_UCHAR*)&out[0], &size);

      if (rc != PCRE2_ERROR_NOMEMORY || size > out.length())
         out.resize(size == PCRE2_UNSET ? 0 : size);
   }

   if (rc < 0)
      return failed(rule, rc);

   if (rc == 0 || out == subject || (out.empty() && &subject == &event.title))
      return false;

   if (!isUtf8(out))
      return failed(rule, brokenText);

   subject = out;
   return true;
}

//***************************************************************************
// Apply Rule - true if something was changed
//***************************************************************************

bool cEpgRules::applyRule(Compiled& rule, cEpgRuleEvent& event)
{
   if (!setTitle(rule, event.title))
      return false;

   // checked once, before the first field is changed

   if (rule.cond)
   {
      const std::string& text = *fieldOf(event, rule.rule.condField);
      int rc = pcre2_match(rule.cond.get(), (PCRE2_SPTR)text.c_str(), text.length(), 0, 0, rule.condMatch.get(), rule.context.get());

      if (rc < 0)
         return failed(rule, rc);
   }

   if (rule.rule.substitute)
   {
      bool changed {false};

      for (const auto& field : rule.fields)
         changed = substitute(rule, event, *fieldOf(event, field)) || changed;

      return changed;
   }

   // named groups

   const std::string& subject = *fieldOf(event, *rule.fields.begin());
   int rc = pcre2_match(rule.re.get(), (PCRE2_SPTR)subject.c_str(), subject.length(), 0, 0, rule.match.get(), rule.context.get());

   if (rc < 0)
      return failed(rule, rc);

   // work on a copy, the groups refer to the subject and the rule is skipped if the title gets empty

   cEpgRuleEvent e = event;
   const PCRE2_SIZE* pos = pcre2_get_ovector_pointer(rule.match.get());
   const uint32_t count = pcre2_get_ovector_count(rule.match.get());

   if (rule.content && e.contents.empty())
   {
      char contents[10];
      snprintf(contents, sizeof(contents), "0x%x,", rule.content);
      e.contents = contents;
   }

   for (int g = 0; g < rgCount; g++)
   {
      const uint32_t n = rule.groups[g];

      if (!n || n >= count || pos[2*n] == PCRE2_UNSET || pos[2*n+1] < pos[2*n])
         continue;

      const std::string value = subject.substr(pos[2*n], pos[2*n+1] - pos[2*n]);

      auto append = [&value](std::string& s)  { s = s.empty() ? value : s + " " + value; };
      auto prepend = [&value](std::string& s) { s = s.empty() ? value : value + " " + s; };
      auto fill = [&value](std::string& s)    { if (s.empty()) s = value; };

      switch (g)
      {
         case rgATitle:        append(e.title);          break;
         case rgPTitle:        prepend(e.title);         break;
         case rgTitle:         e.title = value;          break;
         case rgAShortText:    append(e.shortText);      break;
         case rgPShortText:    prepend(e.shortText);     break;
         case rgShortText:     e.shortText = value;      break;
         case rgADescription:  append(e.description);    break;
         case rgPDescription:  prepend(e.description);   break;
         case rgDescription:   e.description = value;    break;
         case rgRating:        setRating(e.rating, value); break;
         case rgGenre:         fill(e.genre);            break;
         case rgCountry:       fill(e.country);          break;
         case rgYear:          fill(e.year);             break;
      }
   }

   if (e.title.empty() && !event.title.empty())
      return false;

   if (e.title == event.title && e.shortText == event.shortText && e.description == event.description &&
       e.genre == event.genre && e.country == event.country && e.year == event.year &&
       e.contents == event.contents && e.rating == event.rating)
      return false;

   for (const auto* s : { &e.title, &e.shortText, &e.description, &e.genre, &e.country, &e.year })
      if (!isUtf8(*s))
         return failed(rule, brokenText);

   event = e;
   return true;
}

//***************************************************************************
// Parse regexp.conf
//
//   [!][<channels>:]<field>[?<field>~m/<pattern>/<flags>]=s/<pattern>/<replacement>/<flags>
//   [!][<channels>:]<field>[?<field>~m/<pattern>/<flags>]=m/<pattern>/<flags>
//***************************************************************************

static std::string channelsOf(const std::string& list, std::string& error)
{
   std::string result;

   for (std::string id : toSet(list))
   {
      if (id.find_first_not_of("0123456789-") == std::string::npos)
      {
         error = "Kanalnummern werden nicht unterstützt, bitte Kanal-IDs benutzen";
         return "";
      }

      // the epg2vdr stores the id without a RID of 0

      size_t parts {1};

      for (char c : id)
         parts += c == '-';

      if (parts == 5 && id.compare(id.length() - 2, 2, "-0") == 0)
         id.erase(id.length() - 2);

      result += (result.empty() ? "" : ",") + id;
   }

   return result;
}

static bool parseExpression(const std::string& text, cEpgRule& rule, std::string& error)
{
   if (text.length() < 3 || (text[0] != 's' && text[0] != 'm') || text[1] != '/')
   {
      rule.pattern = text;           // only the pattern, without delimiter and flags
      return true;
   }

   const size_t last = text.rfind('/');

   if (last < 2)
   {
      error = "Das Muster ist nicht mit '/' abgeschlossen";
      return false;
   }

   rule.flags = text.substr(last + 1);
   rule.substitute = text[0] == 's';

   const std::string body = text.substr(2, last - 2);

   if (!rule.substitute)
   {
      rule.pattern = body;
      return true;
   }

   for (size_t p = body.find('/'); p != std::string::npos; p = body.find('/', p + 1))
   {
      if (p && body[p-1] == '\\')
         continue;

      rule.pattern = body.substr(0, p);
      rule.replacement = body.substr(p + 1);
      return true;
   }

   error = "Die Ersetzung fehlt, erwartet wird s/Muster/Ersetzung/";
   return false;
}

static bool parseLine(std::string text, cEpgRule& rule, std::string& error)
{
   if (text[0] == '!')
      text.erase(0, 1);

   size_t p = text.find('=');

   if (p == std::string::npos)
   {
      error = "Das Gleichheitszeichen fehlt";
      return false;
   }

   std::string left = text.substr(0, p);

   if (!parseExpression(text.substr(p + 1), rule, error))
      return false;

   if ((p = left.find(':')) != std::string::npos)
   {
      rule.channels = channelsOf(left.substr(0, p), error);
      left.erase(0, p + 1);

      if (!error.empty())
         return false;
   }

   if ((p = left.find('?')) != std::string::npos)
   {
      std::string cond = left.substr(p + 1);
      const size_t tilde = cond.find("~m/");
      const size_t last = cond.rfind('/');

      left.erase(p);

      if (tilde == std::string::npos || last < tilde + 3)
      {
         error = "Die Bedingung ist nicht lesbar, erwartet wird Feld?Feld~m/Muster/";
         return false;
      }

      rule.condField = cond.substr(0, tilde);
      rule.condPattern = cond.substr(tilde + 3, last - tilde - 3);
      rule.condFlags = cond.substr(last + 1);
   }

   rule.field = left;

   return cEpgRules::check(rule, error) == success;
}

// name of a rule without comment

static std::string describe(const cEpgRule& rule)
{
   static const std::pair<const char*, const char*> labels[] =
      { { "title", "Titel" }, { "shorttext", "Untertitel" }, { "description", "Beschreibung" } };

   const std::set<std::string> fields = toSet(rule.field);
   std::string s;

   for (const auto& l : labels)
      if (fields.count(l.first))
         s += (s.empty() ? "" : ", ") + std::string(l.second);

   s += ": " + rule.pattern;

   return !rule.substitute ? s : s + (rule.replacement.empty() ? " löschen" : " → " + rule.replacement);
}

// shorten to the size of the name, at the end of a word if there is one in the second half

static std::string toName(std::string s)
{
   static const std::string dots {"…"};

   if (s.length() <= maxRuleName)
      return s;

   size_t len = maxRuleName - dots.length();
   const size_t blank = s.rfind(' ', len);

   if (blank != std::string::npos && blank > maxRuleName / 2)
      len = blank;

   while (len && (s[len] & 0xC0) == 0x80)               // don't cut inside of a UTF-8 character
      len--;

   return s.substr(0, len) + dots;
}

// take the field into the rule before if this is the only difference

static bool merge(cEpgRule& to, const cEpgRule& rule)
{
   const std::set<std::string> fields = toSet(to.field);

   if (!to.substitute || !rule.substitute || to.pattern != rule.pattern || to.flags != rule.flags || to.replacement != rule.replacement ||
       to.channels != rule.channels || to.condField != rule.condField || to.condPattern != rule.condPattern || to.condFlags != rule.condFlags)
      return false;

   // the condition of the second one would be checked with the text changed by the first one

   if (fields.count(rule.field) || fields.count(to.condField))
      return false;

   std::string list;

   for (const char* f : { "title", "shorttext", "description" })
      if (fields.count(f) || rule.field == f)
         list += (list.empty() ? "" : ",") + std::string(f);

   to.field = list;

   return true;
}

std::vector<cEpgRuleLine> parseRegexpConf(const std::string& text)
{
   std::vector<cEpgRuleLine> result;
   std::stringstream in(text);
   std::string s;
   std::string comment;
   int line {0};
   bool named {false};           // the last rule has a comment
   bool mergeable {false};       // the last rule is the line before and valid

   while (std::getline(in, s))
   {
      line++;

      if (!s.empty() && s.back() == '\r')
         s.pop_back();

      if (s.find_first_not_of(" \t") == std::string::npos)
      {
         comment.clear();
         mergeable = false;
         continue;
      }

      if (s[0] == '#')
      {
         // the comment above a rule is its name, without disabled rules and beginning behind a separator or headline

         if (s.find("=s/") != std::string::npos || s.find("=m/") != std::string::npos)
            continue;

         const size_t from = s.find_first_not_of("# \t-");

         if (from == std::string::npos || s.compare(0, 3, "###") == 0)
            comment.clear();
         else
            comment += (comment.empty() ? "" : " ") + s.substr(from, s.find_last_not_of(" \t") - from + 1);

         continue;
      }

      cEpgRuleLine l;

      l.line = line;
      l.text = s;
      l.ok = parseLine(s, l.rule, l.error);

      if (l.ok && comment.empty() && mergeable && merge(result.back().rule, l.rule))
      {
         result.back().text += "\n" + s;

         if (!named)
            result.back().rule.name = toName(describe(result.back().rule));

         continue;
      }

      named = !comment.empty();
      mergeable = l.ok;
      l.rule.name = toName(named ? comment : l.ok ? describe(l.rule) : "Zeile " + std::to_string(line));
      result.push_back(l);
      comment.clear();
   }

   return result;
}
