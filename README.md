# Über diesen Fork

Dies ist ein Fork von [horchi/vdr-plugin-epg2vdr](https://github.com/horchi/vdr-plugin-epg2vdr). Das Originalprojekt wird weiterhin von horchi gepflegt. Seine Änderungen übernehme ich, soweit möglich. Hier entwickle ich für meinen eigenen Bedarf weiter: mehrere VDRs mit wenigen Tunern und einem gemeinsamen NAS. Jeder kann sich herauspicken, was er brauchen kann. Jedes Thema liegt in einem eigenen Branch.

Meine Änderungen entstehen mit Unterstützung von KI (Claude). Ich prüfe und teste sie auf meinen eigenen VDRs, bevor sie hier landen.

Einige Themen brauchen passende Änderungen in epgd ([MINIXJR/vdr-epg-daemon](https://github.com/MINIXJR/vdr-epg-daemon)). Dann zuerst epgd installieren, danach epg2vdr: Neue Tabellen und Spalten legt nur epgd an.

Die Originalbeschreibung steht in [README](README).

## Branches

Wer alles zusammen installieren möchte, nimmt in epgd, epg2vdr und scraper2vdr den Branch `MINIXJR`. Die Anleitung steht im [Wiki](https://github.com/MINIXJR/vdr-epg-daemon/wiki/Installation).

`fix/` (Fehlerkorrektur) und `feature/` (neue Funktion) setzen auf dem Stand von horchi auf und lassen sich ohne meine übrigen Änderungen übernehmen. Baut ein Branch auf einem anderen auf, steht das dabei. `fork/fix/` und `fork/feature/` sind für meinen Fork gedacht und brauchen meist weitere Änderungen daraus. Branches mit `pr/` stammen noch aus der Zeit vor diesem Schema.

| Branch | Inhalt | baut auf | passt zu epgd |
|---|---|---|---|
| `MINIXJR` | alles zusammen, so wie ich es installiere | – | `MINIXJR` |
| `pr/update-thread-stop` | den Update-Thread beim Beenden von VDR sauber stoppen | – | – |
| `pr/lost-recording-trigger` | einen Aufnahmestart nicht verlieren, der während des Abgleichs der Aufnahmen kommt | – | – |
| `fork/feature/tuner-capabilities` | die Empfangsgeräte des VDRs und ihre Kanäle in die Datenbank schreiben | – | `fork/feature/vdr-tables` |
| `fork/feature/missing-recording-storage` | Aufnahmen eines nicht erreichbaren Aufnahmeordners (NAS aus) nicht als gelöscht markieren, sondern eine einstellbare Zahl von Tagen behalten | `pr/update-thread-stop` | `fork/feature/vdr-tables` |
| `fork/feature/recording-errors` | Fehlerstellen der Aufnahmen aus der Index-Datei zählen und nach markad, VPS oder EPG einordnen | `pr/update-thread-stop` | `fork/feature/recording-errors` |
| `fork/feature/common-recordings` | Netzlaufwerke erkennen: neue Einstellung „automatisch“ für die zentrale Aufnahmeablage, ein Eintrag je Aufnahme im NAS für alle VDRs | `fork/feature/missing-recording-storage`, `fork/feature/recording-errors` | `fork/feature/common-recordings` |
| `fork/feature/keep-live-tuner` | neue Einstellung: einen Tuner für Live-TV frei halten, die Konfliktprüfung von epgd berücksichtigt das | `fork/feature/common-recordings` | `fork/feature/timer-move-proposals` |

`pr/update-thread-stop` und `pr/lost-recording-trigger` liegen bei horchi als PR #11 und #10.
