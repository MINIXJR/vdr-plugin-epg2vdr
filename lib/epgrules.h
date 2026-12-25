/*
 * epgrules.h
 *
 * See the README file for copyright information
 *
 */

#pragma once

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "common.h"

//***************************************************************************
// EPG Rules
//  - correct the data of an event by regular expressions (PCRE2), like the
//    regexp.conf of the VDR plugin epgfixer
//  - without access to the database, VDR or HTTP
//***************************************************************************

// changed fields of an event

enum EpgRuleField
{
   rfTitle       = 1,
   rfShortText   = 2,
   rfDescription = 4
};

struct cEpgRule
{
   long id {0};
   int pos {0};
   bool active {false};
   std::string name;
   std::string sources {"extern"};    // comma separated, 'extern' -> all but 'vdr'
   std::string channels;              // comma separated channel ids, empty -> all
   std::string condField;             // optional, the rule is applied only if this field matches condPattern
   std::string condPattern;
   std::string condFlags;
   std::string field;                 // title, shorttext or description, with 'substitute' also a comma separated list
   std::string pattern;               // {title} stands for the title of the event, also in condPattern
   std::string flags;                 // g i m s u x X
   std::string replacement;           // only used with 'substitute'
   bool substitute {false};           // replace the match, else take the named groups
};

struct cEpgRuleEvent
{
   std::string source;
   std::string channelId;
   std::string title;
   std::string shortText;
   std::string description;
   std::string genre;
   std::string country;
   std::string year;
   std::string contents;              // DVB genre codes, "0x10,"
   int rating {na};
};

class cEpgRules
{
   public:

      // take the active rules in the given order, broken rules are skipped and reported in 'errors'

      int set(const std::vector<cEpgRule>& rules, std::vector<std::string>& errors);

      // apply all rules, returns the mask of the changed text fields (EpgRuleField)
      //   event without source: the sources of the rules are ignored
      //   used: gets the ids of the rules which changed something

      int apply(cEpgRuleEvent& event, std::set<long>* used = nullptr);

      bool empty() const { return rules.empty(); }
      bool hasSource(const std::string& source) const;       // is there an active rule for it?

      // problems while applying the rules, one per rule until the next set()

      std::vector<std::string> takeWarnings();

      // the rules switched off since the last set() as their pattern is too expensive

      const std::vector<std::string>& tooExpensive() const { return expensive; }

      static int check(const cEpgRule& rule, std::string& error);

   private:

      struct Compiled;

      static std::shared_ptr<Compiled> compile(const cEpgRule& rule, std::string& error);
      bool setTitle(Compiled& rule, const std::string& title);
      bool substitute(Compiled& rule, const cEpgRuleEvent& event, std::string& subject);
      bool applyRule(Compiled& rule, cEpgRuleEvent& event);
      bool failed(Compiled& rule, int code);
      bool failed(Compiled& rule, const std::string& text);

      std::vector<std::shared_ptr<Compiled>> rules;
      std::vector<std::string> warnings;
      std::vector<std::string> expensive;
      size_t reported {0};               // number of 'expensive' already returned by takeWarnings()
};

//***************************************************************************
// Read the Rules of a regexp.conf (epgfixer)
//  - one entry per rule, all inactive, with the reason if it can't be used
//  - the name is the comment above the rule, else a short description
//  - the same replacement for several fields one below the other becomes one rule
//***************************************************************************

struct cEpgRuleLine
{
   int line {0};                 // the first one
   std::string text;
   bool ok {false};
   std::string error;
   cEpgRule rule;
};

std::vector<cEpgRuleLine> parseRegexpConf(const std::string& text);
