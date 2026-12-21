# Schranken Pfäffikon ZH

Sagt voraus, wann die fünf Bahnschranken rund um den Bahnhof Pfäffikon ZH geschlossen sind. Grundlage sind die Echtzeit-Fahrplandaten von search.ch.

- **Webseite:** https://cossu299.github.io/schranken-pfaeffikon/
- **Display:** Elecrow CrowPanel 5.0" ESP32 HMI (800×480, Touch, Acrylgehäuse), Firmware in `firmware/`
- **Gemeinsame Werte:** `config.json` (Lage der Übergänge, Fahrzeiten, Kalibrierung, Modell). Webseite und Display lesen beide diese Datei. Das Display holt sie stündlich neu.

| Nr. | Übergang | Lage ab Bahnhofmitte |
|---|---|---|
| 1 | Hochstrasse | 580 m Richtung Kempten |
| 2 | Hittnauerstrasse | 345 m Richtung Kempten |
| 3 | Russikerstrasse | 167 m Richtung Fehraltorf |
| 4 | Obermattstrasse | 450 m Richtung Fehraltorf |
| 5 | Kemptthalstrasse | 966 m Richtung Fehraltorf |

Die Lage stammt aus den Streckenkilometern in OpenStreetMap.

## Kalibrieren

1. Auf der Webseite unter «Kalibrieren» beim jeweiligen Übergang «Geht zu» und «Ist auf» tippen, genau in dem Moment.
2. Nach 3–4 Messungen «Übernehmen».
3. Unter Einstellungen «Werte kopieren» und den Text an Claude schicken. Er kommt dann in `config.json` (die Versionsnummer wird erhöht), und das Display übernimmt ihn innert einer Stunde.

## Display bespielen

Einmalig: PlatformIO ist unter `~/.platformio/penv` installiert.

1. Das CrowPanel per USB-C-Kabel an den Mac anschliessen. Es muss ein Datenkabel sein, nicht nur ein Ladekabel.
2. Im Ordner `firmware/`:

   ```bash
   ~/.platformio/penv/bin/pio run -e crowpanel5 -t upload
   ```

   Falls das Hochladen nicht startet: BOOT-Taste gedrückt halten, kurz RESET drücken, BOOT loslassen, nochmals versuchen.
3. Beim ersten Start öffnet das Display ein WLAN «Schranken-Setup». Mit dem Handy verbinden und dein Heim-WLAN auswählen. Das Passwort tippst du selbst ein, es wird nur auf dem Board gespeichert.
4. WLAN neu einrichten: In den ersten 2 Sekunden nach dem Einschalten den Bildschirm berühren.

Bedienung: Die vier Knöpfe unten («jetzt», «+2 Min», «+5 Min», «+10 Min») stellen ein, wann du losfährst. Die Kacheln zeigen den Zustand jetzt und, im unteren Streifen, bei deiner Ankunft («Ank. ok» oder die Wartezeit). Von 22 bis 6 Uhr ist der Bildschirm gedimmt. Nach 1 Minute ohne Berührung geht er aus; Antippen weckt ihn (dieser Tipp löst keinen Knopf aus, die Abfahrt springt auf «jetzt»).

Verbindung: Kommt der Fahrplan nicht mehr durch (z. B. nach einem Router-Neustart), baut das Display das WLAN nach etwa 1 Minute neu auf und startet nach etwa 5 Minuten ohne Erfolg ganz neu. Oben steht so lange in Rot «Keine Verbindung zum Fahrplan».

Die Pins und Timings stammen aus Elecrows eigener Beispielkonfiguration (Board-Version V3.0, gilt laut Elecrow auch für V1/V2).

## Grenzen

- Güterzüge und Dienstfahrten stehen in keinem Fahrplan und werden nicht erkannt.
- Die Schliesszeiten sind ein Modell (Vorwarnzeit, Bremsen, Anfahren, Zuglänge). Ohne Kalibrierung liegen sie eher auf eine halbe bis ganze Minute genau.
