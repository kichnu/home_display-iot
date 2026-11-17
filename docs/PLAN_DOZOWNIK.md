# Plan wdrożenia panelu — etap 4: dozownik

Stan: 2026-11-17, etap Z0 zamknięty — plan zaakceptowany.

Kontekst: `docs/nodes/dozownik.md` (lista punktów v2), `docs/PLAN_DOLEWKA.md` i `docs/PLAN_TERMOSTAT.md` (wzorzec:
transport, etapy, pending/ACK, reguły w sterowniku), `~/dev-knowledge/esp32/espnow-sync.md`. Projekt węzła:
`dosing_system-iot` (XIAO ESP32-S3, 192.168.10.3, FW 4.0.0, commit `821d308`).

## Zakres (ustalenia 2026-11-17)

Panel pokazuje plan dnia wszystkich kanałów, a steruje tylko trzema rzeczami: stop awaryjny, notatki (pełna
edycja), tracker parametrów (wpis pomiaru). Harmonogram, dawki, kalibracja, dawka ręczna, praca ciągła pompy,
szablony parametrów i historia pomiarów zostają w web GUI.

| Funkcja | Na panelu | Źródło w węźle |
|---|---|---|
| Tabela kanałów | wiersz = włączony kanał; kolumny niżej; wyłączone kanały zwinięte do jednej linii | `ChannelConfig`, `ChannelDailyState`, `ChannelCalculated` |
| Dozowanie teraz | wyróżniony wiersz + odliczanie | `activeChannel`, `activeRemainingMs` |
| Stan dozownika | Pracuje / Wstrzymany (stop) / Zatrzymany (błąd krytyczny) | `schedulerEnabled`, `systemHalted`, `CriticalErrorState` |
| Stop awaryjny | duży przycisk zawsze aktywny, bez dialogu (safety 0) | nowe `emergencyStop()` |
| Wznów | po stopie, z dialogiem (safety 1); nieaktywny przy błędzie krytycznym | `dosingScheduler.setEnabled(true)` |
| Notatki | pełna edycja puli 12 notatek (klawiatura ekranowa), przypisanie notatki do kanału, „bez notatki” | `SharedNotes` |
| Tracker parametrów | lista parametrów (ogólnych) z ostatnią wartością, wpis nowego pomiaru z klawiatury numerycznej | `ParamLog` |
| Alarmy | pasek alarmów + lista na L2 | `CriticalErrorState`, `events_failed` |

Poza panelem: kasowanie błędu krytycznego (tylko przycisk 5 s na węźle albo web GUI — decyzja 2026-11-17),
szablony parametrów (nazwa, jednostka, kanały), edycja i usuwanie pomiarów, wykresy, log zdarzeń, PIN blokady.

## Tabela kanałów

```
 Kanał           Dziś                   Dawki    Następna        Notatka
 ● Calcium       12.0 / 20.0 ml ▓▓▓░░    3/5     14:15           nowy pojemnik
 ● Magnesium      4.0 / 10.0 ml ▓▓░░░    2/5 ✕1  14:30
 ● KH buffer     20.0 / 20.0 ml ▓▓▓▓▓    5/5     jutro 02:15
 ● Iron           —                      —       dziś wolne → pt
 ▶ Phyto (pow.)  dozuje… 42 s            …       teraz
   CH6, CH8 wyłączone
```

- Dziś: podano / dawka dobowa + pasek postępu (dawka dobowa nie ma osobnej kolumny).
- Dawki: wykonane / zaplanowane dziś, nieudane na czerwono (`✕n`).
- Następna: godzina najbliższej dawki; `jutro HH:MM`, gdy dzisiejsze wykonane; `dziś wolne → <dzień>`, gdy dziś nie
  jest dniem dawkowania kanału. Najbliższa dawka w całym dozowniku podświetlona. W stanie Wstrzymany kolumna
  wyszarzona.
- Notatka: aktywna notatka kanału; dotknięcie otwiera wybór notatki dla kanału.
- CH7 (pompa powietrza, tryb czasowy): sekundy zamiast ml.
- Następną dawkę liczy węzeł (zna godziny, dni, wykonane eventy i przesunięcie kanału), panel tylko wyświetla.

Kafelek L1 „Dozownik”: najbliższa dawka (`Calcium 14:15`), linia 2: postęp dnia (`13/25 dawek`) albo
„Wstrzymany” / „Zatrzymany”; kolor wg najgorszego alarmu, Wstrzymany tylko kolorem (jak Serwis).

## Stop awaryjny

Dziś `/api/pump-stop` wyłącza jedną pompę trybu „hold”. Nowa funkcja w węźle `emergencyStop()`:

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

## Notatki — pełna edycja

- Ekran notatek: 12 slotów puli, dotknięcie → edycja w okienku z klawiaturą ekranową LVGL (układ QWERTY + polskie
  znaki ąćęłńóśźż pod przyciskiem Alt), licznik bajtów (limit 29 B UTF-8 — polska litera zajmuje 2 B), Zapisz /
  Anuluj, Wyczyść (safety 1, gdy notatka jest przypisana do kanału).
- Wybór notatki dla kanału: z tabeli (kolumna Notatka) → lista puli + „bez notatki”.
- „Brak notatki” = `0xFF` (decyzja 2026-11-17; dziś wskazanie na pusty slot, indeks spoza zakresu przycinany do
  0). Zmiana w węźle i web GUI, bez zmiany układu FRAM; dotychczasowe wskazania na pusty slot traktowane jak brak.

## Tracker parametrów

- Parametr ogólny (decyzja 2026-11-17): panel pokazuje wszystkie szablony bez podziału na kanały.
- Lista: nazwa, ostatnia wartość z jednostką, wiek (`3 dni`), strzałka zmiany względem poprzedniej.
- Wpis: dotknięcie → klawiatura numeryczna (duże klawisze, przecinek, minus), u góry poprzednia wartość → Zapisz →
  „wysłano”, ACK, toast. Czas pomiaru nadaje węzeł (RTC).
- Pole `channel` rekordu: pierwszy kanał z `channel_mask` szablonu (wartości i tak są globalne per szablon, web GUI
  pokazuje je w każdym kanale z przypisanym szablonem); szablon bez kanałów → 0.
- Edycja i usuwanie pomiarów tylko w web GUI.

## Warunek wstępny w węźle: zapis atomowy notatek i trackera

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
| `DS_STATUS` | dozownik → broadcast, co 5 s + od razu po zmianie | nazwa, fw, stan (pracuje / wstrzymany / zatrzymany), błąd krytyczny + kanał, aktywny kanał + sekundy, per kanał (8 × ~12 B): flagi (włączony, dziś dzień dawkowania, poprawny), dziś ml ×10, dawka dobowa ×10, wykonane / zaplanowane / nieudane, następna dawka (dzień +0…7, HH:MM), indeks notatki; `names_rev`, `notes_rev`, `params_rev`, `cmd_nonce`, UTC — ok. 150 B |
| `DS_CATALOG` | dozownik → panel (unicast na żądanie, broadcast po zmianie) | część katalogu z numerem wersji: nazwy kanałów (1 ramka), notatki (2 ramki po 6), szablony z ostatnią i poprzednią wartością (4 ramki po 5) |
| `DS_CATALOG_REQ` | panel → dozownik | która część i strona (panel po starcie albo przy zmianie `*_rev`) |
| `DS_CMD` | panel → dozownik | `cmd_id`, `cmd_nonce`, komenda, argumenty (tekst notatki ≤ 30 B mieści się w ramce) |
| `DS_ACK` | dozownik → panel | `cmd_id`, wynik, nowa wersja katalogu |

Komendy: `STOP`, `RESUME`, `NOTE_SET` (slot, tekst), `NOTE_SELECT` (kanał, slot / brak), `PARAM_ADD` (szablon,
wartość). Wyniki ACK: `OK`, `HALTED`, `BAD_SLOT`, `BAD_TEXT` (za długi / niepoprawny UTF-8), `BAD_VALUE` (NaN / inf),
`FRAM_ERROR`, `STALE_NONCE`, `BAD_CMD`.

## Alarmy na panelu

| Kod | Prio | Kasowanie |
|---|---|---|
| `CRIT_PUMP_TIMEOUT`, `CRIT_FRAM`, `CRIT_RTC` (latch, master relay off) | P1 | tylko na węźle (przycisk 5 s) lub web GUI; panel pokazuje „kasowanie na dozowniku” |
| `DOSE_FAILED` (per kanał) | P2 | auto o północy |
| `DOSER_OFFLINE` (panel) | P2 | auto po powrocie statusu |
| `RTC_BATTERY` | P3 | auto (jeśli dozownik to wykrywa — do sprawdzenia przy Z1) |

Wstrzymany (po stopie) to status, nie alarm — kolor kafelka.

## Zmiany w firmware dozownika

1. Operacje atomowe notatek i trackera + liczniki wersji; web GUI na nowych operacjach (warunek wstępny, Z1).
2. `emergencyStop()` (pompy + master relay off, harmonogram off) + `RESUME` przez wspólną bramkę komend; przycisk
   STOP w web GUI.
3. `0xFF` = brak notatki.
4. Wyliczanie następnej dawki per kanał (dla statusu; web GUI może z tego skorzystać).
5. `src/network/espnow_panel.*` jak w termostacie: init po Wi-Fi, `WiFi.setSleep(false)`, kolejka RX, obsługa
   w `loop()`.

Uwaga: komentarze w dozowniku są po polsku (CLAUDE.md projektu) — nowe po angielsku, zgodnie z zasadą ogólną.

## Etapy

| # | Etap | Repo | Kryterium |
|---|---|---|---|
| Z0 | Plan, odpowiedzi na pytania, lista punktów v2 | panel | plan zaakceptowany — ✅ 2026-11-17 |
| Z1 | Operacje atomowe notatek / trackera, wersje, `0xFF` brak notatki, web GUI na nowych operacjach | dozownik | web GUI działa jak dotąd, dwie karty przeglądarki nie nadpisują sobie zmian |
| Z2 | `emergencyStop()` / `RESUME` + bramka komend, STOP w web GUI | dozownik | stop w każdym trybie pracy pompy (harmonogram, ręczna, kalibracja, ciągła, powietrze), stan po restarcie |
| Z3 | `DS_STATUS` + `DS_CATALOG` (nadawanie), następna dawka | dozownik | ramki w logu panelu, `bad HMAC 0`, wartości = web GUI |
| Z4 | Ekrany w symulatorze: kafelek, tabela, stop / wznów, notatki z klawiaturą, tracker z klawiaturą numeryczną | panel | układ zaakceptowany na PC |
| Z5 | Adapter `src/doser/`, dane na żywo, katalog, `DOSER_OFFLINE`, pamięć (Serial `i`) po klawiaturze i czcionce z polskimi znakami | panel | stan zgodny z web GUI, alarm po odłączeniu |
| Z6 | `DS_CMD` / `DS_ACK` w dozowniku + klawisze testowe Serial panelu | dozownik + panel | komendy, powtórka bez ponownego wykonania, `STALE_NONCE` |
| Z7 | Sterowanie z ekranu | panel | macierz testów niżej |

## Testy (Z7)

| Scenariusz | Oczekiwane | Wynik |
|---|---|---|
| Stop w trakcie dawki z harmonogramu | pompa i master relay off < 1 s, Wstrzymany, event przerwany, web GUI zgodne | |
| Stop w trakcie dawki ręcznej / kalibracji / pracy ciągłej z web GUI | pompa stop, Wstrzymany | |
| Stop przy błędzie krytycznym | przyjęty (przekaźniki off), błąd zostaje | |
| Restart dozownika po stopie | dalej Wstrzymany | |
| Wznów | dialog, master relay on, harmonogram działa jak po dzisiejszym włączeniu z web GUI; przy błędzie krytycznym odmowa `HALTED` | |
| Edycja notatki z polskimi znakami | tekst zgodny w web GUI, limit bajtów pilnowany | |
| Notatka zmieniona z panelu przy otwartej karcie web GUI | web GUI pokazuje nową treść, nie nadpisuje jej | |
| Przypisanie / brak notatki dla kanału | tabela i web GUI zgodne | |
| Pomiar z panelu | rekord w web GUI z czasem RTC, ostatnia wartość na panelu | |
| Utracony ACK (ponowienie `PARAM_ADD`) | jeden rekord, nie dwa | |
| Dozownik offline | `DOSER_OFFLINE` ≤ 15 s, sterowanie zablokowane | |

## Pytania

1. ~~Wyłączone kanały~~ (2026-11-17): zwinięte do jednej linii.
2. ~~Tracker~~ (2026-11-17): parametr ogólny.
3. ~~Notatki~~ (2026-11-17): pełna edycja na panelu.
4. ~~Stop pompy~~ (2026-11-17): stop awaryjny działający w każdym momencie cyklu.
5. ~~Kasowanie błędu krytycznego~~ (2026-11-17): tylko na węźle (i web GUI), nie z panelu.
6. ~~Master relay przy stopie~~ (2026-11-17): tak, wyłączany przy `STOP`, włączany przy `RESUME`.
7. ~~Dawki z czasu wstrzymania~~ (2026-11-17): bez zmian istniejącego działania harmonogramu.
8. ~~`0xFF` = brak notatki~~ (2026-11-17): tak.
