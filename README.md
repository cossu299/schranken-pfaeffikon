# Schranken Pfäffikon ZH

Sagt voraus, wann die fünf Bahnschranken rund um den Bahnhof Pfäffikon ZH geschlossen sind. Grundlage sind die Echtzeit-Fahrplandaten von search.ch.

- **Webseite:** https://cossu299.github.io/schranken-pfaeffikon/
- **Display:** ESP32 «Cheap Yellow Display» ESP32-2432S028R (2.8", Touch), Firmware in `firmware/`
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

1. Das Board per USB-Kabel (Datenkabel, nicht nur Ladekabel) an den Mac anschliessen.
2. Im Ordner `firmware/`:

   ```bash
   ~/.platformio/penv/bin/pio run -e cyd -t upload
   ```

   Hat das Board **zwei** USB-Buchsen, oder sind Farben und Bild falsch, stattdessen `-e cyd2usb` nehmen.
3. Beim ersten Start öffnet das Display ein WLAN «Schranken-Setup». Mit dem Handy verbinden und dein Heim-WLAN auswählen. Das Passwort tippst du selbst ein, es wird nur auf dem Board gespeichert.
4. WLAN neu einrichten: Beim Einschalten den Bildschirm gedrückt halten.

Bedienung: Die vier Knöpfe unten («jetzt», «+2», «+5», «+10») stellen ein, wann du losfährst. Die Kacheln zeigen den Zustand jetzt und, im unteren Streifen, bei deiner Ankunft («Ank ok» oder die Wartezeit).

## Grenzen

- Güterzüge und Dienstfahrten stehen in keinem Fahrplan und werden nicht erkannt.
- Die Schliesszeiten sind ein Modell (Vorwarnzeit, Bremsen, Anfahren, Zuglänge). Ohne Kalibrierung liegen sie eher auf eine halbe bis ganze Minute genau.
