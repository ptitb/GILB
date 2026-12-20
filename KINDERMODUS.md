# Kindermodus voor de Echo Mini (8 GB)

Doel: een eenvoudige bladerbediening voor kinderen op een SNOWSKY Echo Mini (8 GB), gebouwd op GILB. Grote plaatjes, met een beetje tekst: de kaartnaam, de titel van het nummer, nummer x / y en de tijd.

Ontwerp: Figma, pagina "UI design" in [Snowsky ECHO Mini](https://www.figma.com/design/nqOIyYe8pWv5PNLD0DXnbV/Snowsky-ECHO-Mini) (10 schermen op 320 x 170).

## Uitgangspunten
- Branch `kids-mode` van de fork `ptitb/GILB`; `upstream` is `AlanRSV/GILB`.
- Een aparte modus, geen Look: Modern en Retro blijven ongewijzigd. De kindermodus gebruikt de kleurrollen van het actieve thema, dus werkt met elk thema. Covers altijd in volle kleur, ook onder Retro.
- Code in een eigen overlay (`firmware/ui/kids.c`, het modes-venster) met kleine haakjes in het vaste deel (`ui/nav.c`), naar het voorbeeld van het idle screen. Wijzigingen in bestaande bestanden zo klein mogelijk, zodat updates van upstream te mergen blijven.
- Test eerst in de simulator, daarna pas een `HIFIEC90.IMG` voor de speler.

## Functies (eerste versie)
1. **Kaarten:** elke map in `/Internal/KAARTEN/` is een kaart (maximaal 24, op naam gesorteerd). Het plaatje is `cover112.rgb` in de map (maak het op de pc met `tools/make_covers.py` uit een `cover.png` of `cover.jpg`). Zonder cover: een kleurvlak met een zachte cirkel.
2. **Carrousel:** de gekozen kaart groot in het midden, de vorige en volgende half in beeld en gedimd, stippen voor de positie.
3. **Kaartscherm:** PLAY in de carrousel start de kaart vanaf het begin en opent het kaartscherm: de cover links, rechts de tekst en een stip per nummer (bij meer dan 12 een balkje), onderaan een voortgangsbalk met de tijden.
4. **Volume:** VOL+ en VOL- tot een maximum dat de ouder instelt.
5. **Afgeschermd:** de normale GILB (instellingen, bibliotheek, mappen) alleen via een knopcombinatie.
6. **Batterij:** rechtsboven een icoon in drie stappen: vol (70 % of meer), half (30 tot 69 %), bijna leeg (onder 30 %, rood); aan de kabel groen met een bliksem.
7. **Rustig scherm:** grote plaatjes en symbolen, geen lijsten. Tekst alleen voor de kaart: de naam onder de cover in de carrousel; op het kaartscherm (cover links) de kaartnaam, de titel van het nummer (maximaal twee regels), nummer x / y en de verstreken en resterende tijd. In Retro het pixel-lettertype.

Niet in deze versie: dag en nacht, favorietenknop.

## Knoppen

| Knop | Carrousel | Kaartscherm |
|---|---|---|
| BACK | Volgende kaart | Volgend nummer (op het laatste nummer: niets) |
| BACK vasthouden | | Terug naar de carrousel, de muziek speelt door |
| MENU | Vorige kaart | Vorig nummer (op het eerste nummer: niets) |
| PLAY | Kaart vanaf het begin, naar het kaartscherm (de kaart die al speelt: terug naar het kaartscherm) | Pauze / verder |
| VOL+ / VOL- | Volume tot de limiet | Volume tot de limiet |
| POWER | Tik: scherm aan/uit; 2 s: uit (geen power-menu) | Hetzelfde |

Na het laatste nummer stopt de kaart en blijft het kaartscherm staan; PLAY start hem opnieuw.

**Uitgang voor de ouder:** VOL+ vasthouden, dan VOL- (de sneltoetsbalk), dan MENU 3 seconden vasthouden. Een balkje bovenin vult zich; daarna de normale GILB tot de volgende keer aanzetten. Weer terug: Settings > Display > Kids mode (staat na de uitgang op Off; één druk is On), of de speler opnieuw aanzetten. Permanent uit: `kids=off` in `GILB.TXT`.

**USB voor de ouder:** in de kindermodus komt bij de kabel geen vraag (alleen een laadscherm). Sneltoetsbalk (VOL+ vast, dan VOL-), dan PLAY 3 seconden vasthouden: de vraag USB disk / USB DAC / Charge only.

## Instellingen (`GILB.TXT`)

```
kids=on                 # kindermodus bij het aanzetten
kids_vol_max=-20        # maximaal volume in dB, -90..0 (alleen hier in te stellen)
kids_saver_off=5        # screensaver: na zoveel minuten het scherm echt uit (0 = nooit)
```

## Niet mogelijk op deze hardware
- Geen kaartlezer of NFC: "kaarten" zijn mappen.
- Geen draaiknoppen: zes knoppen (zie `docs/KEYS.md`).
- Geen PNG-decoder op de speler: covers worden op de pc omgezet naar `cover112.rgb`.

## Stappen

| Stap | Wat | Stand |
|---|---|---|
| 0 | Simulator op macOS, ARM-compiler, test-image (`sim/kids/mkcards.sh`) | klaar |
| 1 | Ruimte in core A: kortere logregels (2976 naar 3496 B vrij) | klaar |
| 2 | Skelet: instelling, overlay, haakjes, uitgang voor de ouder | klaar (core A 3152 B vrij) |
| 3 | Carrousel met covers, bladeren, balkje voor de ouder | klaar (overlay 1624 B) |
| 4 | Kaartscherm: stippen, vorig/volgend nummer, BACK vasthouden terug; PLAY start de kaart; USB-vraag zichtbaar; tekst (naam, titel, x / y, tijd) | klaar (core A 3116 B vrij, overlay 4068 B) |
| 5 | Volume met maximum, ook met het scherm uit; volumeband; titel als de kaart klaar is | klaar (core A 3560 B vrij, overlay 4672 B) |
| 5b | Batterij rechtsboven in drie stappen; carrousel 3 px lager | klaar (overlay 5084 B) |
| 6 | `HIFIEC90.IMG` bouwen en testen op de speler | klaar: op de 8 GB-speler getest, alles werkt (eerste installatie via het updateprogramma van stock 5.1.0) |
| 7 | Systeemschermen: opstartscherm (SPLASH.RGB), screensaver (gedimd), klok, uit (maan), batterij leeg | klaar, getest op de speler (core A 3380 B vrij, overlay 7424 B) |
| 8 | Koptelefoon eruit, opladen (USB-vraag alleen voor de ouder), kaart zonder liedjes, Kids mode in Settings in één keer terug | klaar, getest op de speler (core A 3328 B vrij, overlay 9160 B) |

## Bouwen en testen (macOS)

```
export PATH="$HOME/opt/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/bin:$PATH"
make cfw-ap BOARD=8g REVERSE_LISTS=1                     # core A, met de geheugencontrole
make sim BOARD=8g REVERSE_LISTS=1                        # simulator
sh sim/kids/mkcards.sh build/kids                        # test-image met 7 kaarten
build/sim/rechord_sim_8g build/kids/internal.img         # bekijken (pijltjes, Enter, Esc, M, P)
make cfw-img BOARD=8g REVERSE_LISTS=1 STOCK_IMG="../ECHO MINI V5.1.0/HIFIEC51.IMG"   # image voor de speler
```

Geheugen: core A moet minimaal 3072 B vrij houden. De Arm GNU Toolchain 13.3 op de Mac geeft andere groottes dan de compiler van upstream (WSL); meet altijd met de Mac-build.
