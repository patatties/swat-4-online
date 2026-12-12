# SWAT 4 Online

Modernisering van SWAT 4 (en The Stetchkov Syndicate) voor makkelijk online spelen, met behoud van de
vertrouwde interface.

## Doelen

- Courante LAN- en Steam-multiplayer, via Spacewar (AppID 480), met een lobby-browser om lopende games te vinden.
- Het versienummer van de mod staat klein in het main menu.
- Automatische updates via GitHub-releases bij het starten.

## Wat je nodig hebt

Een eigen, legaal verkregen kopie van SWAT 4. Deze repo bevat geen originele gamebestanden en zal die ook
nooit bevatten.

## Voor ontwikkelaars en agents

Werkafspraken staan in [`AGENTS.md`](AGENTS.md). Issues en verzoeken lopen via
[gamesdev-tracker](https://github.com/patatties/gamesdev-tracker).

## Disclaimer

SWAT 4 is een handelsmerk van de respectieve eigenaren. Dit is een onofficieel fanproject zonder banden met
de rechthebbenden.

## Bouwen

Nodig: Visual Studio Build Tools 2022 met C++.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1
```

Daarna maak je met je eigen spelmap (met `Content` en `ContentExpansion`) het databestand naast de exe. `modmap` bevat `swat4online.dll`:

```powershell
& "SWAT 4.exe" --pack "D:\mijn-swat4-map" "modmap"
```

## Hoe het werkt

- `SWAT 4.bin` bevat het spel. Alleen programma's en DLL's worden uitgepakt, naar `Documenten\My Games\SWAT 4\cache`.
- De mod leest alle andere spelbestanden rechtstreeks uit de `.bin` en zet alles wat het spel schrijft in `Documenten\My Games\SWAT 4`.
- Registerwaarden van het spel komen in `registry.ini` in diezelfde map. In het Windows-register komt niets.
- De launcher kijkt bij het starten naar de nieuwste release en werkt zichzelf en de mod bij.
- Achtergrondtests: `SWAT4ONLINE_TESTMODE=1` (geen geluid, focus of muis), `SWAT4ONLINE_HOME=<map>` (apart profiel) en `SWAT4ONLINE_NOUPDATE=1`.

## Stand van zaken (2026-12-12)

- Inpakken van het echte spel werkt. Beide spellen laden uit de `.bin` en starten, maar liepen in de achtergrondtest vast.
- **Start het spel nog niet met `SWAT4ONLINE_TESTMODE=1` op een pc waar iemand werkt.** Het spel negeert `StartupFullscreen=False` en schakelt het scherm steeds naar 800x600 volledig scherm. Waarschijnlijk loopt het vast doordat de testmodus tegelijk de focus weigert.
- Eerst nodig: de testmodus moet Direct3D 9 (`CreateDevice` en `Reset`) dwingen om in een venster te draaien. Daarna pas opnieuw testen, ook zonder testmodus.
