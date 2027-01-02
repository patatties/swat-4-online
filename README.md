# SWAT 4 Online

Modernisering van SWAT 4 (en The Stetchkov Syndicate) voor makkelijk online spelen, met behoud van de
vertrouwde interface.

## Doelen

- Courante LAN- en Steam-multiplayer, via Spacewar (AppID 480), met een lobby-browser om lopende games te vinden.
- Het versienummer van de mod staat klein in het main menu.
- Moderne resoluties (ook ultrawide) en framerates.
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

CMake genereert FileVersion en ProductVersion voor de launcher en de mod-DLL uit `VERSION` via `src/common/version.rc.in`. Controleer beide gebouwde bestanden met `python tests/fixed-version.py <Release-map>`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1
```

Daarna maak je met je eigen spelmap (met `Content` en `ContentExpansion`) het databestand naast de exe. `modmap` bevat `swat4online.dll` en Valves `steam_api.dll` (32-bit, niet in deze repo):

```powershell
& "SWAT 4.exe" --pack "D:\mijn-swat4-map" "modmap"
```

Wil je alles in een enkele exe, zonder `.bin`? Voeg ze samen met `"SWAT 4.exe" --single "D:\spellen\SWAT 4.exe"`.

## Hoe het werkt

- `SWAT 4.exe` start altijd The Stetchkov Syndicate, want daar zit SWAT 4 in. Met `--original` start je het oorspronkelijke spel, met de Career van 13 missies.
- `SWAT 4.bin` bevat het spel. Alleen programma's en DLL's worden uitgepakt, naar `Documenten\My Games\SWAT 4\cache`.
- De mod leest alle andere spelbestanden rechtstreeks uit de `.bin` en zet alles wat het spel schrijft in `Documenten\My Games\SWAT 4`.
- Registerwaarden van het spel komen in `registry.ini` in diezelfde map. In het Windows-register komt niets.
- De launcher kijkt bij het starten naar de nieuwste release en werkt zichzelf en de mod bij. Een exe zonder `.bin` laat dat over aan een kleine kopie van de launcher in `Documenten\My Games\SWAT 4\update`, want een draaiende exe kan zichzelf niet wijzigen.

- Steam loopt via Spacewar (AppID 480). Elke Steam-speler krijgt een virtueel adres (127.77.x.y), zodat Steam-spellen gewoon in de LAN-lijst van Join Game staan.
- Wie via het spelmenu een LAN-spel host terwijl Steam draait, maakt ook een openbare Steam-lobby. Zet een wachtwoord op het spel om het besloten te houden.
- 0.1.13: TwoFly kan bij `--original` of `--tss` voor `--host-lan` of `--join-lan` één keer `--no-update` meegeven. Alleen voor die start vervallen de updatecontrole en cachefallback. De launcher controleert de uitgepakte DLL tegen het archief, herstelt een afwijking of stopt vóór het spel verdergaat.
- 0.1.12: `--original --join-lan 127.0.0.1:50000` of `--tss --join-lan 127.0.0.1:50000` verbindt via de lokale spelproxy, zonder Steam-lobby. Vereist exact één editie en de door de launcher gekozen lokale poort (1024–65535, zonder voorloopnul). Geen extra argumenten; ongeldige invoer geeft afsluitcode 2. Gebruik voor gewone LAN-verbindingen de bestaande spelbrowser.
  Alleen een rechtstreeks gestarte LAN-host beantwoordt lokaal op UDP 10480 `FF FF FF FF` + `getinfo party`. Het antwoord is `FF FF FF FF` + `infoResponse` + LF en `\sleutel\waarde`-paren: `challenge=party`, `protocol=1`, `gamename=swat4|tss`, `listening=1`, `isPrivate=0`, `mapname`, `gametype`, `clients`, `sv_maxclients`. De eigen LAN-browserpoort 10481 moet tijdig de huidige bezetting, spelvorm en open toegang bevestigen. Dit is geen publieke serverlijst. Nog niet in het spel geverifieerd.
- Vanaf 0.1.11 opent `--original --host-lan coop FoodWall 0 900 5 1` rechtstreeks de LAN-briefing, **zonder Steam of wachtwoord**. Voor de uitbreiding: `--tss --host-lan barricade FoodWall 1 900 5 1 1`.
  Na `--host-lan`: speltype (`coop`, `barricade`, `vip`, `rapid`), gezamenlijke kaartnaam zonder `SP-` of `MP-`, schade aan teamgenoten (`0`, `0.5`, `1`), seconden per ronde (`0`, `300`, `600`, `900`, `1800`), rondes (`1`, `3`, `5`, `10`), teamnamen (`0` of `1`) en alleen bij PvP respawn (`0` of `1`). Deze start gebruikt een afzonderlijke `TwoFlyLAN.ini` voor de gekozen editie, niet de eigen kaartrotatie.
- Het versienummer staat rechtsonder in de menu's.

### Beeld

- Het spel draait in een venster zonder rand over het hele scherm. De resolutie van Windows verandert nooit. Kies je een lagere resolutie, dan wordt het beeld passend vergroot.
- Bij de eerste start kiest het spel de resolutie van je scherm. Onder Settings, Video staan alle resoluties van dat scherm.
- Op een breed scherm zie je meer links en rechts, met dezelfde hoogte als op 4:3. Menu's en HUD staan onvervormd in het midden.
- De framerate volgt de verversingssnelheid van je scherm, ook online. Zet `fps_limit` in `Documenten\My Games\SWAT 4\swat4online.ini` op een getal voor een andere limiet, of op `-1` voor het oude gedrag.
- Het spel mag 4 GB geheugen gebruiken in plaats van 2 GB.

### Geluid

- Geluid en microfoon gaan altijd via de standaardapparaten van Windows (Instellingen, Geluid), nooit via de communicatieapparaten. Een Bluetooth-headset schakelt daardoor alleen naar de belmodus (hands-free) als hij ook je standaardmicrofoon is.
- `logs\mod.log` toont bij elke start de standaardapparaten van Windows en welk apparaat het spel voor geluid en microfoon krijgt (regels met `audio:`).

### Logs en feedback

- F8 in het hoofdmenu, of `"SWAT 4.exe" --feedback`, opent een formulier. Het zet een ingevuld issue op GitHub klaar in de browser; de speler verstuurt het zelf. Er zit dus geen GitHub-sleutel in de exe.
- Gebruikersnaam, pc-naam, IP-adressen en Steam-nummers worden uit de logs gehaald. Een adres kan niet alles bevatten, dus het volledige log komt ook op het klembord.
- Na een crash bewaart de launcher de melding in `logs\crash.log` en biedt hij het formulier één keer aan.
- Uitgebreid loggen: zet `debug=1` in `swat4online.ini`, of start met `--debug`. Alles staat in `Documenten\My Games\SWAT 4\logs`.
- Een vastgelopen spel houdt de exe bezet. De update vraagt dan om SWAT 4 te sluiten.

## Testen op de achtergrond

Het spel draait op een onzichtbaar bureaublad, zonder geluid, focus of muis. Er is geen risico voor wie op dezelfde pc werkt.

```powershell
powershell -ExecutionPolicy Bypass -File tools\test.ps1 start -Game tss
powershell -ExecutionPolicy Bypass -File tools\test.ps1 shot -Name menu.png
powershell -ExecutionPolicy Bypass -File tools\test.ps1 stop
```

- `-Peer 1` en `-Peer 2` (met een eigen `-TestHome`) bootsen twee Steam-spelers na. `send "invite 1"` neemt een uitnodiging aan.
- `-Screen 3440x1440` doet alsof het scherm die resolutie heeft.
- `-Steam` gebruikt de echte Steam. Hosten maakt dan een echte, zichtbare lobby.
- Andere opdrachten voor `send` staan bovenin `src/mod/testmode.cpp`.

## Release maken

Release notes are always in English and start with what changed for the player under `New`, `Changed` and `Fixed`, one short line per change. Build details come after that or in this README. TwoFly shows them as plain text under What's new.

1. Verhoog `VERSION` en draai `tools\release.ps1`. De bestanden komen in `..\work\release\<versie>` (C:\DEV\GamesDev\swat-4\work).
2. Test de update zonder te publiceren: zet `SWAT4ONLINE_UPDATEDIR` op die map en start een oudere versie.
3. Publiceer de drie bestanden als assets van `v<versie>`. Zet er nooit spelbestanden, de ingepakte exe of de `.bin` bij.
4. Staat de release op GitHub, zet hem dan (nooit ervoor) ook op de ondertekende updatelijst: `python C:\DEV\GamesDev\_tools\r2\updates.py publish swat-4-online`. Het spel vraagt eerst die lijst en dan GitHub. Test: `tests\update-list-test.py`.

## Stand van zaken (2026-12-12)

Getest op de achtergrond:

- Hoofdmenu van beide spellen, en de trainingsmissie van SWAT 4.
- Hosten en meedoen in beide spellen, met twee spelers op een pc, zonder CD-key.
- Een echte Steam-lobby aanmaken, en de auto-update van launcher en mod vanuit een lokale map en vanaf GitHub.
- Alles in een exe zonder `.bin`: starten, bijwerken, en starten na een afgebroken update.
- Menu's, HUD, zoom en teamcamera op 3440x1440 en 1920x1080, met nagebootste schermgrootte; een missie op 137 beelden per seconde.
- Instellingen blijven bewaard na een update.

Nog te testen:

- Beeldvullend op een echt beeldscherm.
- Samen spelen boven de 60 beelden per seconde.
- Geheugengebruik in een lange sessie. In de achtergrondtest lekken bij elk beeldje twee handles in `Present`, oorzaak onbekend. `mod.log` krijgt elke vijf minuten een regel `geheugen:`.
- Samen spelen via Steam met twee accounts, en een echte Steam-uitnodiging.

"Internet" kiezen bij het hosten werkt niet: dat vraagt een CD-key en de gestopte GameSpy-servers. Kies LAN.
