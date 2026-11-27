# DOZOWNIK — lista punktów

Projekt: `dosing_system-iot` (commit `96b3349`, firmware 4.0.0), XIAO ESP32-S3, 192.168.10.3.
Aktualizacja 2026-11-27: Z1 i Z2 zrobione w węźle; nazwa kanału = wybrany tekst z puli (web GUI od 2026-11-22),
szablony trackera wspólne dla kanałów.
Wersja 2: 2026-11-17 — zakres panelu wg `docs/PLAN_DOZOWNIK.md`. Wersja 1 (2026-10-25, FW z pojemnikami,
pending do północy i `DosedTracker`) nieaktualna: te funkcje usunięto z firmware.

Dozownik 8 kanałów (pompy perystaltyczne, CH7 = pompa powietrza w trybie czasowym). Harmonogram: parzyste godziny
2–22 (11 eventów), dni tygodnia, przesunięcie kanałów `CHANNEL_SLOT_MAP × 15 min` (CH1 i CH5–CH7 o godzinę
później). Zapisana konfiguracja działa od razu: reszta dnia = (dawka dobowa − podano dziś) / pozostałe sloty.
Jedna pompa naraz, walidacja GPIO PRE/RUN/POST, przekaźnik master odcinający zasilanie pomp.

## Sprzęt

| Element | Rola | Źródło |
|---|---|---|
| 8 przekaźników pomp (GPIO 16, 17, 18, 12, 13, 14, 15, 11) | aktuatory | `config/config.h` `PUMPS_PINS` |
| Wejścia walidacji GPIO | potwierdzenie pracy pompy, wykrycie zaklejenia | `hardware/relay_controller.*` |
| Przekaźnik master (GPIO38) | odcięcie wszystkich pomp przy błędzie krytycznym i `STOP` — stan 2026-11-27: niezamontowany (GPIO sterowane, brak twardego odcięcia przy zaklejonym przekaźniku pompy) | `hardware/safety_manager.*` |
| Buzzer (GPIO39), przycisk (GPIO40) | alarm; 5 s przytrzymania = kasowanie błędu krytycznego | `safety_manager.*` |
| DS3231, FRAM MB85RC256V | czas, konfiguracja, stany dzienne, błędy, notatki, tracker | `hw_health` pilnuje obu |

## Aktuatory — FMEA

| Aktuator | Błąd / skutek | Ochrona na węźle | Safety komend z panelu |
|---|---|---|---|
| Pompa kanału | przedawkowanie (zaklejony przekaźnik, duplikat komendy) | jedna pompa naraz, timeout 180 s, walidacja POST, master relay, limity dawek | panel nie uruchamia pomp; `STOP` safety 0 |
| Pompa kanału | brak dawki (przewód, pompa) | walidacja PRE/RUN → `events_failed` | — |
| Pompa kanału | praca ciągła „hold” z web GUI | backstop 60 s | `STOP` |
| Harmonogram | wznowienie po stopie przy niesprawdzonej przyczynie | odmowa przy błędzie krytycznym | `RESUME` safety 1 |
| Notatki / tracker | nadpisanie zmian (web GUI zapisuje całe struktury) | operacje atomowe + wersje (Z1) | tracker 0 (wpis); notatki / nazwy z panelu niezmienialne (2026-11-27) |

## Parametry węzła

| ID | key | Etykieta | Kat. | Typ | Dostęp | Jedn. | Zakres / krok | Panel | Safety | Odśw. | Faza | Źródło / uwagi |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0–8 | wspólne | | | | | | | | | | MVP | `alarm_mute` — brak (kasowanie tylko na węźle) |
| 16 | `doser_state` | Stan | ST | ENUM `Pracuje\|Wstrzymany\|Zatrzymany` | RO | | | tak | | zm | MVP | `isDoserStopped()` (`stopped`), `systemHalted` |
| 17 | `critical_error` | Błąd krytyczny | ST | ENUM `—\|Timeout pompy\|FRAM\|RTC\|Nieznany` | RO | | | tak | | zm | MVP | `CriticalErrorType` |
| 18 | `critical_channel` | Kanał błędu | ST | INT | RO | | 0–7 | tak | | zm | MVP | `CriticalErrorState.channel` |
| 19 | `active_channel` | Dozuje kanał | ST | INT | RO | | −1–7 | tak | | zm | MVP | `activeChannel` |
| 20 | `active_remaining` | Pozostało | RO | INT | RO | s | | tak | | zm | MVP | `activeRemainingMs / 1000` |
| 21 | `emergency_stop` | Stop | AC | ACTION | X | | | tak | 0 | | MVP | `cmdEmergencyStop()` (Z2): wszystkie pompy i master relay off, harmonogram off (FRAM); bieżąca dawka = nieudana |
| 22 | `resume` | Wznów | AC | ACTION | X | | | tak | 1 | | MVP | `cmdResume()` (Z2): master relay on + `setEnabled(true)`; odmowa `HALTED`; dawki z czasu wstrzymania jak dziś |
| 23 | `notes_rev`, `params_rev` | wersje katalogu | DG | INT | RO | | | protokół | | zm | MVP | Z1 (`notesRev`, `paramsRev`); `names_rev` odpada — nazwa kanału z puli |
| 24 | `daily_reset` | Reset doby | AC | ACTION | X | | | web | 2 | | — | `/api/daily-reset` |

## Parametry kanału (blok, `id = 64 + ch × 16 + offset`, ch = 0–7)

| Off. | key | Etykieta | Kat. | Typ | Dostęp | Jedn. | Zakres / krok | Panel | Safety | Odśw. | Faza | Źródło / uwagi |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0 | `ch_name` | Nazwa | CF | STRING | RO | | ≤ 29 B UTF-8 | tak | | `notes_rev` | MVP | tekst puli wskazany przez `ch_note_idx` (od 2026-11-22); zmiana tylko w web GUI (PIN); `ChannelLabel` usuwane w Z3 |
| 1 | `ch_enabled` | Włączony | CF | BOOL | RO | | | tak | | zm | MVP | wyłączone zwinięte do jednej linii |
| 2 | `ch_valid` | Konfiguracja poprawna | ST | BOOL | RO | | | tak | | zm | MVP | `ChannelState == CONFIGURED`; inne = kolumny „—” |
| 3 | `ch_today` | Dziś | RO | FIX1 | RO | ml (CH7: s) | | tak | | zm | MVP | `today_added_ml` |
| 4 | `ch_daily_dose` | Dawka dobowa | CF | FIX1 | RO | ml (CH7: s) | | tak | | zm | MVP | mianownik kolumny „Dziś” |
| 5 | `ch_events_done` | Wykonane | RO | INT | RO | | 0–11 | tak | | zm | MVP | `completedToday` |
| 6 | `ch_events_planned` | Zaplanowane dziś | RO | INT | RO | | 0–11 | tak | | zm | MVP | eventy kanału w dzień dawkowania, 0 w dzień wolny |
| 7 | `ch_failed_today` | Nieudane | ST | INT | RO | | | tak | | zm | MVP | `failedToday` → alarm `DOSE_FAILED` |
| 8 | `ch_dosing_day` | Dziś dawkuje | ST | BOOL | RO | | | tak | | zm | MVP | `days_bitmask` & dzień tygodnia |
| 9 | `ch_next_dose` | Następna | RO | dzień +0…7, HH:MM | RO | | | tak | | zm | MVP | nowe, liczone w węźle |
| 10 | `ch_note_idx` | Nazwa (wybór z puli) | RO | INT | RO | | 0–11, `0xFF` = brak | tak | | `notes_rev` | MVP | wybór tylko w web GUI |
| 11 | `ch_single_dose` | Dawka jednorazowa | RO | FIX2 | RO | ml | | web | | zm | — | `calc.single_dose_ml` |
| 12 | `ch_manual_dose` | Dawka ręczna | AC | ACTION | X | | | web | 2 | | — | decyzja 2026-11-17: tylko web |
| 13–15 | — | rezerwa | | | | | | | | | | |

Tylko web GUI: harmonogram (godziny, dni), dawka dobowa, kalibracja i `dosing_rate`, dawka ręczna, praca ciągła
pompy, limity per kanał, szablony parametrów, edycja / usuwanie pomiarów, wykresy, log zdarzeń, PIN
blokady, kasowanie błędu krytycznego (`/api/alarm-ack`).

## Notatki = nazwy kanałów (katalog)

| Element | Typ | Panel | Komenda | Uwagi |
|---|---|---|---|---|
| 12 slotów puli | STRING ≤ 29 B UTF-8 | tylko odczyt (katalog) | — | edycja w web GUI (decyzja 2026-11-27) |
| przypisanie do kanału (= nazwa kanału) | INT / `0xFF` | tylko odczyt | — | patrz `ch_note_idx` |

## Tracker parametrów (katalog)

| Element | Typ | Panel | Komenda | Uwagi |
|---|---|---|---|---|
| szablon: nazwa, jednostka | STRING 19 / 7 B | tylko odczyt | — | definicje w web GUI; szablony wspólne dla kanałów (węzeł od 2026-11-22, `channel_mask` nieużywane) |
| ostatnia i poprzednia wartość + czas | float, UTC | tak | — | liczone w węźle z ringu |
| nowy pomiar | float | tak | `PARAM_ADD(tmpl, value)` | czas z RTC węzła; `channel` = `0xFF` (`PARAM_ANY_CHANNEL`) |

## Alarmy

| Kod | Warunek | Prio | Skutek / węzeł | Reakcja | Kasowanie | Źródło |
|---|---|---|---|---|---|---|
| `CRIT_PUMP_TIMEOUT` | pompa pracuje dłużej niż limit | P1 | master relay off, `halted`, buzzer | sprawdzić przekaźnik / pompę kanału | latch, przycisk 5 s na węźle albo web GUI | `ERROR_PUMP_TIMEOUT` |
| `CRIT_FRAM` | błąd FRAM (`hw_health`) | P1 | jw. | serwis | jw., gdy blok działa | `ERROR_FRAM_FAILURE` |
| `CRIT_RTC` | błąd RTC (`hw_health`) | P1 | jw. | serwis | jw., gdy blok działa | `ERROR_RTC_FAILURE` |
| `DOSE_FAILED` (per kanał) | walidacja GPIO PRE/RUN nie potwierdziła dawki | P2 | event `FAILED`, kanał dalej w harmonogramie; także dawka przerwana `STOP` (decyzja 2026-11-27) | sprawdzić przewód / pompę | auto o północy | `events_failed` |
| `DOSER_OFFLINE` (panel) | brak 3 statusów (15 s) | P2 | sterowanie zablokowane | | auto | panel |
| `RTC_BATTERY` | wspólny | P3 | | wymienić baterię | auto | do sprawdzenia, czy dozownik wykrywa |

Wstrzymany (po `STOP`) i stan konfiguracji kanału to statusy, nie alarmy.

## Ustalenia

- [x] `STOP` wyłącza też przekaźnik master, `RESUME` go włącza (2026-11-17).
- [x] Dawki z czasu wstrzymania: bez zmian istniejącego działania harmonogramu (2026-11-17).
- [x] `0xFF` = brak notatki, zmiana w węźle i web GUI (2026-11-17).
- [x] Dawka przerwana `STOP` liczy się jako nieudana (`DOSE_FAILED`), bez osobnego licznika (2026-11-27).
- [x] Notatki / nazwy kanałów na panelu tylko do odczytu, bez `NOTE_SET` / `NOTE_SELECT` (2026-11-27).
- [x] `ChannelLabel` usunięte z dozownika w Z3 (2026-11-27).
