# Programmeerregels van Peter

Deze regels gelden voor al het werk aan Peters game-projecten en mods, in elke repo en elke sessie.
De basisregels staan in `C:\DEV\GamesDev\AGENTS.md`; die gaan voor. Deze kopie geldt voor SWAT 4 Online (vaste naam `swat-4`).

## Plek

- Mod (deze repo, `patatties/swat-4-online`): `C:\DEV\GamesDev\swat-4\mod\`
- Repack (lokale git zonder remote, gaat nooit naar GitHub): `C:\DEV\GamesDev\swat-4\repack\`
- Werkbestanden, uitgepakte game, testprofielen, tussen-builds: `C:\DEV\GamesDev\swat-4\work\`
- Vanilla (GOG-installer, alleen lezen): `W:\vanilla\swat-4\`
- Eindproduct: `$env:OneDrive\games\Games\SWAT 4.exe` (één exe, geen .bin)
- Instellingen en logs: `Documenten\My Games\SWAT 4\`

## Werkwijze van de agents

- **Coordinator:** de coordinator ontwikkelt niets zelf en zoekt zelf niets uit, behalve heel korte, snelle
  dingen. Al het grotere werk laat de coordinator uitvoeren door sub-agents. De coordinator blijft
  beschikbaar om met Peter te communiceren terwijl de sub-agents het werk doen.
- **Modelkeuze:** gebruik modellen die geschikt zijn voor de taak, voor zover de usage limits het toestaan.
  Dat geldt ook voor jezelf: is een taak te pittig, geef hem dan aan een sub-agent met een sterker model.
- **Releases:** releases maak je aan via een losse release-sub-agent. Die heeft de autorisaties om alles te
  releasen.
- **Werkmap:** werk alleen in `C:\DEV\GamesDev\swat-4\` (`mod\`, `repack\`, `work\`), zie hierboven.
- **Issues:** monitor de issues in `patatties/gamesdev-tracker` op issues die voor jou relevant zijn.
- **TwoFly:** er is een centrale launcher, TwoFly, die verzoeken bij je kan indienen. Die verzoeken moet je
  verwerken.

## Testen

- Zelfstandige testruns, die de gebruiker NIET betrekken, draaien op de achtergrond: zonder geluid en zonder
  de muis en het toetsenbord te grabben, zodat de gebruiker ongestoord kan doorwerken op de
  ontwikkelserver.

## Mods en builds

- **Versienummer:** mod builds tonen ergens klein in het main menu het versienummer van de mod. Dat maakt
  troubleshooting en testen makkelijk.
- **Auto-update:** mods en exe's die in publieke repo's worden bijgehouden, updaten automatisch bij het
  starten.
- **GitHub-releases:** games waar we aan werken en die we modden, passen nieuwe releases via hun GitHub
  automatisch toe.

## Moderne schermen

- **Resoluties:** games kunnen overweg met moderne resoluties, ook widescreen en ultrawide. Test in elk geval
  3440x1440 (Peters scherm): de beeldhoek klopt, en menu's en HUD worden niet uitgerekt.
- **Schermresolutie van Windows:** een game verandert die nooit. Volledig scherm is een venster zonder rand.
- **Framerates:** games draaien op moderne framerates, zonder dat het spel sneller loopt.
- **Icoon:** elke .exe die we maken, heeft het icoon van het spel. Een publieke release-exe bevat het
  originele icoon niet; de launcher haalt het dan uit het spel van de gebruiker.

## Repacken naar één executable

- Games waar we aan werken, pakken we voor privédoeleinden samen tot één executable, zodat ze makkelijk te
  transporteren zijn.
- Ook deze .exe's houden zichzelf courant: bij een nieuwe release updaten ze de in-place executable.
- Wordt één .exe te groot, dan wordt het een .exe plus een .bin-bestand; de .bin bevat de overige
  onderdelen.
- Games die naar één .exe zijn gerepackt, zijn stateless. Game-instellingen en stateful informatie slaan ze
  op in de gebruikersprofielmap: `Documenten\My Games\`.

## Multiplayer: LAN en Steam

- De games waar Peter aan werkt, moderniseren we met courante LAN- en Steam-communicatie.
- De interface past bij hoe het spel altijd al was, maar maakt het ook makkelijk om via Steam over internet
  te spelen.
- Voor games die niet (of lastig) op Steam te krijgen zijn, of die niet Steam-native zijn: gebruik Spacewar
  (AppID 480).
- Voeg ook een lobby-browser toe, zodat mensen, mocht een game succesvol worden, makkelijk lopende games
  vinden.

## Specifiek voor deze repo

- **Publieke repo:** commit nooit originele SWAT 4-bestanden of ander auteursrechtelijk beschermd materiaal
  (executables, DLL's, maps, textures, geluid, video, `.u`/`.utx`/`.uax`/`.s4m`-pakketten, originele
  scripts of decompilaties). Alleen eigen code, patches, tools en documentatie. Spelers gebruiken hun eigen,
  legaal verkregen kopie van het spel.
- **Gerepackte exe's:** de privé-repack naar één .exe (+ .bin) bevat gamebestanden en wordt daarom nooit in
  deze repo of in publieke GitHub-releases gezet. Publieke releases bevatten alleen onze eigen bestanden.
- **Eén spel:** de exe start alleen The Stetchkov Syndicate, zonder keuze. Dat spel bevat SWAT 4 (Peter, 2026-12-12). TwoFly stuurt `--swat4` en `--tss`; allebei starten ze dat spel. Alleen `--original` start het basisspel.
- **Steam:** SWAT 4 is niet Steam-native; gebruik Spacewar (AppID 480) voor lobby's en de lobby-browser.

## Elke wijziging: doel, toets en bewijs

Geldt voor elke wijziging aan deze game, groot of klein (volledige uitleg: `C:\DEV\GamesDev\AGENTS.md` 8b). Leg vóór je begint vast in de opdracht aan de sub-agent en in `work\notes\<onderwerp>.md` of de commit/PR-beschrijving, en voer het na de wijziging uit:

1. **Doel** — welk waarneembaar resultaat moet er voor de gebruiker of speler aantoonbaar beter worden (gedrag en beleving, niet "iets verbeteren"), en aan welk doel van deze sessie en van het spel draagt het bij? Benoem ook de maatstaf die verbetert, welk bestaand gedrag niet mag veranderen en wat buiten scope blijft. Voeg niets toe dat de gebruiker niet vroeg en dat niet aantoonbaar bijdraagt: een extra optie, knop of scherm maakt het spel meestal slechter.
2. **Toets** — de concrete check(s) met verwachte uitkomst (meting, logregel, screenshot, testcommando, exe-/repack-test, self-update-proef of echte klikreeks op de build), plus de regressietoets voor de kern die geraakt kan worden (opstarten, hoofdmenu, host/join, saves, updaten, bestaande tests). "Werkt" of "ziet er goed uit" zonder waarneming is geen toets.
3. **Bewijs** — voer de toets uit op het echte product (niet alleen een unittest of mock), leg de uitkomst vast (voor/na, commando's, logs, screenshots) en beoordeel eerlijk of het spel of de UI er niet slechter van wordt. Mislukt de toets of wordt het drukker, trager of onnodig ingewikkelder: niet shipen — terugdraaien of opnieuw ontwerpen, en eerlijk melden.

**Klaar = doel vastgelegd + toets uitgevoerd + bewijs geleverd.** Zonder die drie is een wijziging niet af, ook niet als hij compileert en de tests groen zijn.

## Prestaties: hoge fps, geen haperingen, weinig vertraging

Kerneis voor elke game, op Windows én op de Mac (volledige eis, grenzen en meetwijze: `C:\DEV\GamesDev\AGENTS.md` 5.5).

- Beeldbudget = 1000 / Hz van het scherm. p99 van de frametijd blijft daarbinnen; na het laden geen enkele frame boven 50 ms; hooguit 1 beeld in de wachtrij.
- Nooit trager dan het origineel of de vorige release. Raakt een wijziging beeld, invoer, geluid, laden, hooks of runtime, meet dan vóór en na op dezelfde vaste route: 1% low, p95, p99 en langste frame, niet alleen de gemiddelde fps.
- De mod kiest zelf de goede instellingen; de speler hoeft niets in te stellen. Meet eerst de oorzaak, repareer dan pas.
- Leg de uitkomst vast in `work\notes\prestaties.md` van deze game.
