# Plan wdrożenia panelu — etap 4: dozownik

Stan: 2026-11-27 — Z0–Z1 zamknięte, Z2 w kodzie dozownika (2026-11-22), testy na sprzęcie 7/10 ✅ 2026-11-27
(`docs/TESTY_Z2.md` w repo dozownika); odłożone: 3 (STOP w dawce z harmonogramu), 7–8 (przy błędzie krytycznym).
Przekaźnik master jeszcze niezamontowany. Zmiany web GUI dozownika z 2026-11-22
przeniesione do planu (sekcja „Zmiany w dozowniku po Z0”); pytania 9–11 rozstrzygnięte 2026-11-27 (m.in. nazwy
kanałów / notatki tylko do odczytu na panelu). Z3 zamknięty 2026-11-27 (dozownik nadaje status i katalog, panel
0.12.0 odbiera; wartości zgodne z web GUI). Z4 zamknięty 2026-11-27 (ekrany w symulatorze zaakceptowane). Z5 zamknięty 2026-11-27 (panel 0.13.0: dane na żywo zgodne z web GUI, `DOSER_OFFLINE`). Z6 zamknięty 2026-11-27 (komendy przez Serial panelu). Z7 zamknięty 2026-11-27 (panel 0.15.0: STOP / Wznów i wpis pomiaru z ekranu); odłożone testy: STOP w dawce
z harmonogramu i przy błędzie krytycznym. Etap dozownika zamknięty.

Kontekst: `docs/nodes/dozownik.md` (lista punktów v2), `docs/PLAN_DOLEWKA.md` i `docs/PLAN_TERMOSTAT.md` (wzorzec:
transport, etapy, pending/ACK, reguły w sterowniku), `~/dev-knowledge/esp32/espnow-sync.md`. Projekt węzła:
`dosing_system-iot` (XIAO ESP32-S3, 192.168.10.3, FW 4.0.0 — wersja nie podbita po Z1/Z2, commit `96b3349`).

## Zakres (ustalenia 2026-11-17)

Panel pokazuje plan dnia wszystkich kanałów (z nazwami), a steruje tylko dwiema rzeczami: stop awaryjny i tracker
parametrów (wpis pomiaru). Edycja notatek / nazw kanałów usunięta z panelu 2026-11-27 (od 2026-11-22 notatka
wybrana dla kanału jest jego nazwą, a w web GUI jej zmiana jest za PIN-em i Save). Harmonogram, dawki, kalibracja, dawka ręczna, praca ciągła pompy,
szablony parametrów i historia pomiarów zostają w web GUI.

| Funkcja | Na panelu | Źródło w węźle |
|---|---|---|
| Tabela kanałów | wiersz = włączony kanał; kolumny niżej; wyłączone kanały zwinięte do jednej linii | `ChannelConfig`, `ChannelDailyState`, `ChannelCalculated` |
| Dozowanie teraz | wyróżniony wiersz + odliczanie | `activeChannel`, `activeRemainingMs` |
| Stan dozownika | Pracuje / Wstrzymany (stop) / Zatrzymany (błąd krytyczny) | `isDoserStopped()`, `systemHalted`, `CriticalErrorState` |
| Stop awaryjny | duży przycisk zawsze aktywny, bez dialogu (safety 0) | `cmdEmergencyStop()` (Z2) |
| Wznów | po stopie, z dialogiem (safety 1); nieaktywny przy błędzie krytycznym | `cmdResume()` (Z2) |
| Nazwy kanałów | tylko odczyt: tekst z puli wybrany dla kanału; „bez nazwy” | `SharedNotes`, `ch_note_idx` |
| Tracker parametrów | lista parametrów (ogólnych) z ostatnią wartością, wpis nowego pomiaru z klawiatury numerycznej | `ParamLog` |
| Alarmy | pasek alarmów + lista na L2 | `CriticalErrorState`, `events_failed` |

Poza panelem: kasowanie błędu krytycznego (tylko przycisk 5 s na węźle albo web GUI — decyzja 2026-11-17),
nazwy kanałów i pula notatek (wybór i edycja, za PIN-em), szablony parametrów (nazwa, jednostka), edycja i usuwanie
pomiarów, wykresy, log zdarzeń, PIN blokady.

## Tabela kanałów

```
 Kanał              Dziś                   Dawki    Następna
 ● 1 Calcium        12.0 / 20.0 ml ▓▓▓░░    3/5     14:15
 ● 2 Magnesium       4.0 / 10.0 ml ▓▓░░░    2/5 ✕1  14:30
 ● 3 KH buffer      20.0 / 20.0 ml ▓▓▓▓▓    5/5     jutro 02:15
 ● 4 (bez nazwy)     —                      —       dziś wolne → pt
 ▶ 7 Powietrze      dozuje… 42 s            …       teraz
   CH6, CH8 wyłączone
```

- Dziś: podano / dawka dobowa + pasek postępu (dawka dobowa nie ma osobnej kolumny).
- Dawki: wykonane / zaplanowane dziś, nieudane na czerwono (`✕n`).
- Następna: godzina najbliższej dawki; `jutro HH:MM`, gdy dzisiejsze wykonane; `dziś wolne → <dzień>`, gdy dziś nie
  jest dniem dawkowania kanału. Najbliższa dawka w całym dozowniku podświetlona. W stanie Wstrzymany kolumna
  wyszarzona.
- Kanał: numer + nazwa = tekst z puli wybrany dla kanału (od 2026-11-22 tak samo w web GUI, nagłówek kanału);
  brak wyboru → „bez nazwy” (web GUI: „no name”). Osobna kolumna Notatka znika. Nazwa tylko do odczytu
  (decyzja 2026-11-27).
- CH7 (pompa powietrza, tryb czasowy): sekundy zamiast ml.
- Następną dawkę liczy węzeł (zna godziny, dni, wykonane eventy i przesunięcie kanału), panel tylko wyświetla.

Kafelek L1 „Dozownik”: najbliższa dawka (`Calcium 14:15`), linia 2: postęp dnia (`13/25 dawek`) albo
„Wstrzymany” / „Zatrzymany”; kolor wg najgorszego alarmu, Wstrzymany tylko kolorem (jak Serwis).

## Stop awaryjny

Zrobione w Z2 (dozownik `1a1160a`, 2026-11-22): `cmdEmergencyStop()` / `cmdResume()` w `core/node_commands`,
HTTP `POST /api/emergency-stop|resume`, `stopped` w `/api/dosing-status`, przycisk STOP w web GUI. Szczegóły
realizacji ważne dla panelu:

- bieżąca dawka przerwana stopem jest zapisywana jako nieudana (`_completeDosing(false)`) — podbija `failedToday`,
  czyli na panelu dałaby `DOSE_FAILED` do północy (pytanie 9);
- „Wstrzymany” = harmonogram wyłączony w FRAM; po restarcie węzeł odtwarza stop z tego stanu (master relay off);
- `RESUME` sprawdza błąd krytyczny dwa razy (przy przyjęciu i przy wykonaniu w `loop()`).

Pierwotne założenia (spełnione):

1. wyłącza przekaźniki wszystkich pomp niezależnie od źródła pracy: dawka z harmonogramu, dawka ręczna,
   kalibracja, praca ciągła, pompa powietrza — oraz przekaźnik master (twarde odcięcie na wypadek zaklejonego
   przekaźnika pompy, decyzja 2026-11-17);
2. wyłącza harmonogram (`setEnabled(false)` — zapisywane w FRAM, przetrwa restart); bieżący event kończy się jako
   przerwany;
3. bez buzzera i bez błędu krytycznego (to działanie użytkownika, nie awaria);
4. działa w każdym stanie, także przy błędzie krytycznym i w trakcie zapisu FRAM (wtedy wyłącza przekaźniki
   od razu, resztę po zapisie).

Wspólna bramka komend (`core/node_commands`, jak w termostacie) dla HTTP i ESP-NOW; web GUI dostaje ten sam stop.
Wznowienie: `RESUME` = master relay on + `setEnabled(true)`, odmowa przy błędzie krytycznym (`HALTED`).
Dawki z czasu wstrzymania: bez zmian względem dzisiejszego działania harmonogramu po wyłączeniu i włączeniu
(decyzja 2026-11-17) — stop nie dokłada własnej logiki nadrabiania ani przeliczania.

## Notatki / nazwy kanałów — tylko odczyt

- Decyzja 2026-11-27: pełna edycja notatek z panelu (ustalenie 2026-11-17) usunięta. Notatka wybrana dla kanału
  jest jego nazwą, a w web GUI wybór i edycja są za PIN-em i przyciskiem Save — panel nie omija tej blokady.
- Panel potrzebuje tylko tekstów puli (katalog) i `ch_note_idx` (status), żeby pokazać nazwę w tabeli i na kafelku.
  Bez klawiatury ekranowej QWERTY i bez komend `NOTE_SET` / `NOTE_SELECT`. Polskie znaki nadal potrzebne w czcionce
  (wyświetlanie nazw).
- „Brak notatki” = `0xFF` (decyzja 2026-11-17; dziś wskazanie na pusty slot, indeks spoza zakresu przycinany do
  0). Zmiana w węźle i web GUI, bez zmiany układu FRAM; dotychczasowe wskazania na pusty slot traktowane jak brak.

## Tracker parametrów

- Parametr ogólny (decyzja 2026-11-17): panel pokazuje wszystkie szablony bez podziału na kanały.
- Lista: nazwa, ostatnia wartość z jednostką, wiek (`3 dni`), strzałka zmiany względem poprzedniej.
- Wpis: dotknięcie → klawiatura numeryczna (duże klawisze, przecinek, minus), u góry poprzednia wartość → Zapisz →
  „wysłano”, ACK, toast. Czas pomiaru nadaje węzeł (RTC).
- Pole `channel` rekordu: `PARAM_ANY_CHANNEL` (`0xFF`, rekord niezwiązany z kanałem). Od 2026-11-22 (dozownik
  `27a4994`) szablony są wspólne dla wszystkich kanałów, a tracker w web GUI jest jedną sekcją nad kanałami;
  `channel_mask` zostaje w FRAM nieużywane.
- Edycja i usuwanie pomiarów tylko w web GUI.

## Warunek wstępny w węźle: zapis atomowy notatek i trackera

Zrobione w Z1 (dozownik `5a693e5`, 2026-11-17): `noteSet`, `noteSelect`, `paramAdd(tmpl, channel, value)` itd.
w `core/user_data` (mutex, read-modify-write), `notesRev` / `paramsRev` w `/api/dosing-status` (losowy start po
starcie węzła — panel porównuje tylko na różność), web GUI przeładowuje dane przy zmianie wersji. Po decyzji
2026-11-27 panel z tych operacji używa tylko `paramAdd`; `notesRev` służy mu do odświeżenia nazw.

Web GUI trzyma pełną kopię `SharedNotes` i `ParamLog` i przy każdej zmianie wysyła całość (`POST /api/notes`,
`POST /api/paramlog`). Zmiana z panelu zostałaby nadpisana przy najbliższym zapisie z otwartej karty przeglądarki
(np. dodany pomiar znika). Dlatego przed ESP-NOW:

1. W węźle operacje jednostkowe: `note_set(slot, text)`, `note_select(ch, slot|none)`, `param_add(tmpl, value)`,
   `param_edit(rec, value)`, `param_delete(rec)`, operacje na szablonach; każda podbija licznik wersji (`notes_rev`,
   `params_rev`).
2. Web GUI przechodzi na te operacje (małe POST-y form-encoded) i odświeża dane, gdy licznik wersji w statusie się
   zmieni. Pełny `POST` całej struktury znika.
3. Panel i HTTP korzystają z tych samych funkcji.

## Transport

Jak termostat i dolewka (wariant A): ESP-NOW, własny protokół dozownika, HMAC-SHA256/16 z kluczem z hasła Wi-Fi
i kontekstem `DOSER-ESPNOW-v1:`, nonce dla komend. W panelu adapter `src/doser/`; listener lamp przekazuje ramki
z magic dozownika.

Ramka ESP-NOW ma 250 B, więc dane dzielą się na status cykliczny i katalog.

| Ramka | Kierunek | Treść |
|---|---|---|
| `DS_STATUS` | dozownik → broadcast, co 5 s + od razu po zmianie | nazwa, fw, stan (pracuje / wstrzymany / zatrzymany), błąd krytyczny + kanał, aktywny kanał + sekundy, per kanał (8 × ~12 B): flagi (włączony, dziś dzień dawkowania, poprawny), dziś ml ×10, dawka dobowa ×10, wykonane / zaplanowane / nieudane, następna dawka jako czas UTC (0 = brak w 7 dniach; panel przelicza na czas lokalny i „jutro” — zmiana względem szkicu „dzień + HH:MM”, odporna na zmianę czasu), indeks tekstu (= nazwa kanału); `notes_rev`, `params_rev`, `cmd_nonce`, UTC — 182 B (`doser_proto.h`) |
| `DS_CATALOG` | dozownik → broadcast (po zmianie `*_rev` i na żądanie — także odpowiedź na żądanie idzie broadcastem, katalog nie jest tajny) | część katalogu z numerem wersji: teksty puli (2 ramki po 6), szablony z ostatnią i poprzednią wartością (4 ramki po 5). Ramka nazw kanałów (`ChannelLabel`) odpada — web GUI jej już nie pokazuje |
| `DS_CATALOG_REQ` | panel → dozownik (unicast) | część i strona (`0xFF` = wszystkie); panel ponawia co 2 s, dopóki kopia nie ma wszystkich stron w wersji ze statusu |
| `DS_CMD` | panel → dozownik | `cmd_id`, `cmd_nonce`, komenda, argumenty |
| `DS_ACK` | dozownik → panel | `cmd_id`, wynik, nowa wersja katalogu |

Komendy: `STOP`, `RESUME`, `PARAM_ADD` (szablon, wartość). Wyniki ACK: `OK`, `HALTED`, `BAD_SLOT` (szablon spoza
zakresu / pusty), `BAD_VALUE` (NaN / inf), `FRAM_ERROR`, `BUSY` (FRAM / dane zajęte), `STALE_NONCE`, `BAD_CMD`.
STOP (safety 0) wykonywany także ze starym nonce — zatrzymanie nie szkodzi, a panel bez świeżego statusu musi móc
zatrzymać pompy; HMAC i kontrola `seq` obowiązują. `NOTE_SET` / `NOTE_SELECT` usunięte
2026-11-27.

## Alarmy na panelu

| Kod | Prio | Kasowanie |
|---|---|---|
| `CRIT_PUMP_TIMEOUT`, `CRIT_FRAM`, `CRIT_RTC` (latch, master relay off) | P1 | tylko na węźle (przycisk 5 s) lub web GUI; panel pokazuje „kasowanie na dozowniku” |
| `DOSE_FAILED` (per kanał) | P2 | auto o północy; także dawka przerwana `STOP` (decyzja 2026-11-27: zostaje tak) |
| `DOSER_OFFLINE` (panel) | P2 | auto po powrocie statusu |
| `RTC_BATTERY` | P3 | auto (jeśli dozownik to wykrywa — do sprawdzenia przy Z1) |

Wstrzymany (po stopie) to status, nie alarm — kolor kafelka.

Odłożone (jak przy dolewce i termostacie): lampy liczą ramki dozownika (inny `magic`) jako błędne — `rx_bad` w web
GUI lamp rośnie o ~1 co 5 s plus strony katalogu. Poprawka w lampach (obcy `magic` ignorowany) — razem z kolejną zmianą
w lampach.

## Zmiany w dozowniku po Z0 (stan 2026-11-27)

| Commit | Data | Zmiana | Skutek dla panelu |
|---|---|---|---|
| `5a693e5` | 11-17 | Z1: operacje atomowe notatek / trackera, `notesRev` / `paramsRev`, `0xFF` = brak notatki | warunek wstępny spełniony |
| `1a1160a` | 11-22 | Z2: STOP / RESUME, `stopped` w statusie, STOP w web GUI | patrz „Stop awaryjny”; pytanie 9 |
| `27a4994` | 11-22 | tracker i log zdarzeń jedną sekcją nad kanałami; szablony wspólne, `/api/param-template-assign` usunięte | `PARAM_ADD` z `channel = 0xFF`; panel i tak pokazywał parametry ogólne |
| `76f3a32` | 11-22 | nagłówek kanału: numer, nazwa (= wybrany tekst z puli), zegar UTC, dzisiejsza dawka; nazwa wybierana i edytowana w Ustawieniach, zapis przyciskiem Save (PIN); kanał nieaktywny wyszarzony, bez badge’a stanu | nazwa kanału z puli zamiast `ChannelLabel`: kolumna Notatka scalona z Kanał, `names_rev` i ramka nazw odpadają; pytanie 10 |
| `96b3349` | 11-22 | strona logowania bez ramki informacyjnej | brak |

`ChannelLabel` (nazwa w FRAM) nadal jest zwracana w `/api/channels` (`name`, domyślnie `CHn`) i zapisywana przy Save,
ale web GUI jej nie wyświetla. Decyzja 2026-11-27: usunąć z węzła w Z3 (zapis i odczyt, `name` w `/api/channels`);
obszar FRAM zostaje nieużywany, bez zmiany układu.

## Zmiany w firmware dozownika

1. ✅ Operacje atomowe notatek i trackera + liczniki wersji; web GUI na nowych operacjach (Z1).
2. ✅ `emergencyStop()` (pompy + master relay off, harmonogram off) + `RESUME` przez wspólną bramkę komend; przycisk
   STOP w web GUI (Z2).
3. ✅ `0xFF` = brak notatki (Z1).
4. Usunięcie `ChannelLabel` (Z3, decyzja 2026-11-27).
5. Wyliczanie następnej dawki per kanał (dla statusu; web GUI może z tego skorzystać).
6. `src/network/espnow_panel.*` jak w termostacie: init po Wi-Fi, `WiFi.setSleep(false)`, kolejka RX, obsługa
   w `loop()`.

Uwaga: komentarze w dozowniku są po polsku (CLAUDE.md projektu) — nowe po angielsku, zgodnie z zasadą ogólną.

## Etapy

| # | Etap | Repo | Kryterium |
|---|---|---|---|
| Z0 | Plan, odpowiedzi na pytania, lista punktów v2 | panel | plan zaakceptowany — ✅ 2026-11-17 |
| Z1 | Operacje atomowe notatek / trackera, wersje, `0xFF` brak notatki, web GUI na nowych operacjach | dozownik | web GUI działa jak dotąd, dwie karty przeglądarki nie nadpisują sobie zmian — ✅ 2026-11-17 (`5a693e5`) |
| Z2 | `emergencyStop()` / `RESUME` + bramka komend, STOP w web GUI | dozownik | stop w każdym trybie pracy pompy (harmonogram, ręczna, kalibracja, ciągła, powietrze), stan po restarcie — kod 2026-11-22 (`1a1160a`); testy sprzętowe 7/10 ✅ 2026-11-27, odłożone 3, 7, 8 (`docs/TESTY_Z2.md`) |
| Z3 | `DS_STATUS` + `DS_CATALOG` (nadawanie), następna dawka, usunięcie `ChannelLabel` | dozownik | ramki w logu panelu, `bad HMAC 0`, wartości = web GUI — ✅ 2026-11-27 (dozownik `0f6381f` + ESP-NOW, panel 0.12.0: Serial `d` — 8 kanałów z nazwami, następna dawka, tracker; bad HMAC 0, replay 0) |
| Z4 | Ekrany w symulatorze: kafelek, tabela (nazwa kanału z puli, tylko odczyt), stop / wznów, tracker z klawiaturą numeryczną | panel | układ zaakceptowany na PC — ✅ 2026-11-27 (`scr_doser.cpp`: tabela dnia, po prawej duży Tracker i STOP / Wznów na dole; tracker w 2 kolumnach z wiekiem i strzałką trendu, klawiatura numeryczna w oknie; kafelek: „HH:MM · nazwa”, „n/m dawek dziś”; bit `SF_STOPPED` w statusie — STOP widoczny także przy błędzie krytycznym) |
| Z5 | Adapter `src/doser/`, dane na żywo, katalog, `DOSER_OFFLINE`, pamięć (Serial `i`) po klawiaturze numerycznej i czcionce z polskimi znakami | panel | stan zgodny z web GUI, alarm po odłączeniu — ✅ 2026-11-27 (panel 0.13.0: kafelek, tabela dnia, tracker na żywo; alarmy `DOSER_OFFLINE`, błąd krytyczny P1, nieudane dawki P2; heap internal 105 KB wolne, min 101 KB; dozownik z `SF_STOPPED` wgrany) |
| Z6 | `DS_CMD` / `DS_ACK` w dozowniku + klawisze testowe Serial panelu | dozownik + panel | komendy, powtórka bez ponownego wykonania, `STALE_NONCE` — ✅ 2026-11-27 (panel 0.14.0, klawisze Serial `B` STOP, `N` RESUME, `W` / `T` PARAM_ADD, `C` powtórka, `I` stary nonce: STOP / RESUME OK, powtórka STOP i PARAM_ADD — ta sama odpowiedź, jeden rekord; RESUME ze starym nonce `STALE_NONCE`, szablon spoza zakresu `BAD_SLOT`. STOP wykonywany także ze starym nonce i zastępuje czekającą komendę — safety 0. ACK RESUME pokazuje jeszcze stan sprzed wykonania w `loop()`, wynik w następnym statusie) |
| Z7 | Sterowanie z ekranu | panel | macierz testów niżej — ✅ 2026-11-27 (panel 0.15.0) |

## Testy (Z7)

| Scenariusz | Oczekiwane | Wynik |
|---|---|---|
| Stop w trakcie dawki z harmonogramu | pompa i master relay off < 1 s, Wstrzymany, event przerwany, web GUI zgodne | odłożony (trzeba trafić w porę dawki; jak test 3 z Z2) |
| Stop w trakcie dawki ręcznej / kalibracji / pracy ciągłej z web GUI | pompa stop, Wstrzymany | ✅ 2026-11-27 (kalibracja / Hold to Run; master relay niezamontowany) |
| Stop przy błędzie krytycznym | przyjęty (przekaźniki off), błąd zostaje | odłożony (wymaga wywołania błędu; jak testy 7–8 z Z2) |
| Restart dozownika po stopie | dalej Wstrzymany | ✅ 2026-11-27 |
| Wznów | dialog, master relay on, harmonogram działa jak po dzisiejszym włączeniu z web GUI; przy błędzie krytycznym odmowa `HALTED` | ✅ 2026-11-27 (bez błędu krytycznego; `HALTED` odłożony z testem wyżej) |
| Nazwa kanału z polskimi znakami zmieniona w web GUI | panel pokazuje nową nazwę po zmianie `notes_rev` | ✅ 2026-11-27 |
| Kanał bez nazwy | „bez nazwy” w tabeli, zgodnie z web GUI | ✅ 2026-11-27 |
| Pomiar z panelu | rekord w web GUI z czasem RTC, ostatnia wartość na panelu | ✅ 2026-11-27 |
| Utracony ACK (ponowienie `PARAM_ADD`) | jeden rekord, nie dwa | ✅ 2026-11-27 (Z6, klawisz `C`) |
| Dozownik offline | `DOSER_OFFLINE` ≤ 15 s, sterowanie zablokowane | ✅ 2026-11-27 |

## Pytania

1. ~~Wyłączone kanały~~ (2026-11-17): zwinięte do jednej linii.
2. ~~Tracker~~ (2026-11-17): parametr ogólny.
3. ~~Notatki~~ (2026-11-17): pełna edycja na panelu — zmienione 2026-11-27, patrz pytanie 10.
4. ~~Stop pompy~~ (2026-11-17): stop awaryjny działający w każdym momencie cyklu.
5. ~~Kasowanie błędu krytycznego~~ (2026-11-17): tylko na węźle (i web GUI), nie z panelu.
6. ~~Master relay przy stopie~~ (2026-11-17): tak, wyłączany przy `STOP`, włączany przy `RESUME`.
7. ~~Dawki z czasu wstrzymania~~ (2026-11-17): bez zmian istniejącego działania harmonogramu.
8. ~~`0xFF` = brak notatki~~ (2026-11-17): tak.
9. ~~Dawka przerwana stopem~~ (2026-11-27): zostaje jak w Z2 — liczy się jako nieudana, panel pokazuje `DOSE_FAILED`
   (P2, auto o północy).
10. ~~Nazwa kanału z panelu~~ (2026-11-27): usunięta — nazwy i notatki na panelu tylko do odczytu, bez `NOTE_SET` /
    `NOTE_SELECT` i klawiatury QWERTY.
11. ~~`ChannelLabel`~~ (2026-11-27): usunąć z dozownika w Z3.
