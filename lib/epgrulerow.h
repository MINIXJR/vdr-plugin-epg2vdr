/*
 * epgrulerow.h: EPG rules and events of the database for epgrules.h, the same file in epgd and epg2vdr
 *
 * See the README file for copyright information and how to reach the author.
 *
 */

#pragma once

#include "db.h"
#include "epgrules.h"

//***************************************************************************
// Rule of a Row of Table epgrules
//***************************************************************************

inline cEpgRule ruleOfRow(cDbRow* row)
{
   cEpgRule r;

   r.id = row->getIntValue("ID");
   r.pos = row->getIntValue("POS");
   r.active = row->getIntValue("ACTIVE");
   r.name = row->getStrValue("NAME");
   r.sources = row->getStrValue("SOURCES");
   r.channels = row->getStrValue("CHANNELS");
   r.condField = row->getStrValue("CONDFIELD");
   r.condPattern = row->getStrValue("CONDPATTERN");
   r.condFlags = row->getStrValue("CONDFLAGS");
   r.field = row->getStrValue("FIELD");
   r.pattern = row->getStrValue("PATTERN");
   r.flags = row->getStrValue("FLAGS");
   r.substitute = row->getIntValue("SUBSTITUTE");
   r.replacement = row->getStrValue("REPLACEMENT");

   return r;
}

//***************************************************************************
// Event of a Row of Table events, with the data as stored
//***************************************************************************

inline cEpgRuleEvent ruleEventOfRow(cDbRow* row)
{
   cEpgRuleEvent e;

   e.source = row->getStrValue("SOURCE");
   e.channelId = row->getStrValue("CHANNELID");
   e.title = row->getStrValue("TITLE");
   e.shortText = row->getStrValue("SHORTTEXT");
   e.description = row->getStrValue("LONGDESCRIPTION");
   e.genre = row->getStrValue("GENRE");
   e.country = row->getStrValue("COUNTRY");
   e.year = row->getStrValue("YEAR");
   e.contents = row->getStrValue("CONTENTS");
   e.rating = row->isNull("PARENTALRATING") ? (int)na : (int)row->getIntValue("PARENTALRATING");

   return e;
}

//***************************************************************************
// Set Text of a Row - empty texts are stored as NULL, too long ones are cut between two characters
//***************************************************************************

inline void setText(cDbRow* row, const char* field, const std::string& value)
{
   size_t length = value.length();
   const size_t size = row->getValue(field)->getField()->getSize();

   if (length > size)
      for (length = size; length && (value[length] & 0xC0) == 0x80; length--)
         ;

   if (!length)
      row->getValue(field)->setNull();
   else
      row->setValue(field, value.substr(0, length).c_str());
}

//***************************************************************************
// Restore Originals
//  - get back the data of the provider for all fields changed by the rules
//***************************************************************************

inline void restoreOriginals(cDbRow* event)
{
   const int mask = event->getIntValue("RULEFLG");

   if (mask & rfTitle)
      setText(event, "TITLE", event->getStrValue("ORIGTITLE"));

   if (mask & rfShortText)
      setText(event, "SHORTTEXT", event->getStrValue("ORIGSHORTTEXT"));

   if (mask & rfDescription)
      setText(event, "LONGDESCRIPTION", event->getStrValue("ORIGLONGDESCRIPTION"));

   event->getValue("RULEFLG")->setNull();
}

//***************************************************************************
// Apply Rules
//  - to the data of the provider, see restoreOriginals()
//  - returns the mask of the changed text fields (EpgRuleField)
//***************************************************************************

inline int applyRules(cEpgRules& rules, cDbRow* event)
{
   int mask {0};

   for (const char* f : { "ORIGTITLE", "ORIGSHORTTEXT", "ORIGLONGDESCRIPTION", "RULEFLG" })
      event->getValue(f)->setNull();

   if (rules.empty())
      return mask;

   cEpgRuleEvent e = ruleEventOfRow(event);
   const cEpgRuleEvent org = e;

   mask = rules.apply(e);

   if (e.genre != org.genre)          setText(event, "GENRE", e.genre);
   if (e.country != org.country)      setText(event, "COUNTRY", e.country);
   if (e.year != org.year)            setText(event, "YEAR", e.year);
   if (e.contents != org.contents)    setText(event, "CONTENTS", e.contents);
   if (e.rating != org.rating)        event->setValue("PARENTALRATING", e.rating);

   if (mask & rfTitle)
   {
      setText(event, "TITLE", e.title);
      setText(event, "ORIGTITLE", org.title);
   }

   if (mask & rfShortText)
   {
      setText(event, "SHORTTEXT", e.shortText);
      setText(event, "ORIGSHORTTEXT", org.shortText);
   }

   if (mask & rfDescription)
   {
      setText(event, "LONGDESCRIPTION", e.description);
      setText(event, "ORIGLONGDESCRIPTION", org.description);
   }

   if (mask)
      event->setValue("RULEFLG", mask);

   return mask;
}

//***************************************************************************
// Set Comp Fields
//***************************************************************************

inline void setCompFields(cDbRow* event)
{
   static const char* fields[][2] =
   {
      { "TITLE",           "COMPTITLE" },
      { "SHORTTEXT",       "COMPSHORTTEXT" },
      { "LONGDESCRIPTION", "COMPLONGDESCRIPTION" }
   };

   for (const auto& f : fields)
   {
      if (event->isNull(f[0]))
      {
         event->getValue(f[1])->setNull();
         continue;
      }

      std::string comp = event->getStrValue(f[0]);
      prepareCompressed(comp);
      setText(event, f[1], comp);
   }
}
