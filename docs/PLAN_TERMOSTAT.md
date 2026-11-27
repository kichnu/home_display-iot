# Plan wdrożenia panelu — etap 3: termostat

Stan: 2026-11-27 — T0–T5 zamknięte (dwa scenariusze T5 sprawdzone tylko w symulatorze — niżej). Otwarty T6: energia
ostatnich 24 h na panelu (termostat FW 1.2.0 nadaje ją w statusie od 2026-11-16).

Kontekst: `docs/nodes/termostat.md` (lista punktów v1), `docs/PLAN_DOLEWKA.md` (wzorzec: transport, etapy,
pending/ACK), `~/dev-knowledge/esp32/espnow-sync.md`. Projekt węzła: `thermo_control-iot` (ESP32-S3,
192.168.10.4, FW 1.2.0, commit `8bbf647`).

## Zakres (ustalenia 2026-11-15)

Na panelu: odczyty z karty „System Status” web GUI i wszystkie elementy karty „System Control”. Bez wykresów i bez
ustawień algorytmu (te zostają w web GUI). Energia: tylko zużycie ostatnich 24 h (zmiana 2026-11-27, T6) — w tej
postaci jest teraz w karcie statusu web GUI („Last 24H”, kWh z 2 miejscami).

| Funkcja | Na panelu | Źródło w węźle |
|---|---|---|
| Temperatura | tylko odczyt (bez temp. zadanej), duża wartość, kolor jak w web GUI (grzanie / bufor / chłodzenie / alarm, alarm niski osobnym kolorem) | `getTemperature()` |
| Stan algorytmu | Czuwa / Grzeje / Chłodzi / Za zimno / Za ciepło / Awaria czujnika / Grzałka nieskuteczna | `AlgorithmState` |
| Grzałka, wentylator | kontrolki stanu zawsze widoczne: grzałka ON/OFF, wentylator ON/OFF + % | `isHeaterOn()`, `getFanSpeedPct()` |
| Alarmy | pasek alarmów + lista na L2 | `alarm_flags`, `sensor_fault_latched`, `hw_alarm` |
| Energia 24 h | tylko odczyt, kWh z 2 miejscami (jak web GUI); „—” bez statusu termostatu | `getEnergyWh24h()` → `energy_24h_wh` |
| Auto ⇄ Serwis | przełącznik bez dialogu (jak dolewka), w Serwisie odliczanie do Auto (15 min) | `system-toggle` → idempotentny `SET_MODE` |
| Wycisz alarm | przycisk, bez dialogu, aktywny tylko przy `TEMP_LOW` / `TEMP_HIGH` | `muteActiveAlarms()` |
| Kasuj awarię czujnika | przycisk z dialogiem (safety 1) | `resetSensorFaultLatch()` |
| Grzałka ręcznie | przełącznik ON/OFF, tylko w Serwisie | `/api/test/heater` |
| Wentylator ręcznie | przełącznik ON/OFF + krok ▼▲ 5 %, tylko w Serwisie | `/api/test/fan` |

Poza panelem: pozostała energia (razem, moc, kasowanie liczników — w termostacie tylko API, karta Energy usunięta
z web GUI 2026-11-16), wykresy i historia, log alarmów, ustawienia
algorytmu (`/api/thermo-config`), PIN-lock, seed/clear historii.

## Transport

Jak dolewka (decyzja 2026-11-14, wariant A dla kolejnych węzłów): ESP-NOW, własny protokół termostatu, HMAC-SHA256/16
z kluczem z hasła Wi-Fi i kontekstem `THERMO-ESPNOW-v1:`, nonce dla komend. W panelu adapter `src/thermo/` obok
`src/topoff/`; listener lamp przekazuje ramki z magic termostatu (jak dolewki).

| Ramka | Kierunek | Treść |
|---|---|---|
| `TH_STATUS` | termostat → broadcast, co 5 s + od razu po zmianie | nazwa, fw, temp ×100, `algo_state`, flaga „bufor” (kolor temp.), grzałka, wentylator %, bufor, bity alarmów, alarm wyciszony, latch czujnika, Serwis + sekundy do Auto, `cmd_nonce`, UTC; od FW 1.2.0 `energy_24h_wh` (u32, 74 B — starsze panele czytały 70 B) |
| `TH_CMD` | panel → termostat | `cmd_id`, `cmd_nonce`, komenda, argument |
| `TH_ACK` | termostat → panel | `cmd_id`, wynik, wartość faktyczna, alarmy po komendzie |

Komendy: `SET_MODE` (1 Auto / 0 Serwis, idempotentnie), `ALARM_MUTE`, `SENSOR_RESET`, `HEATER` (0/1, tylko Serwis),
`FAN` (0–100 %, tylko Serwis). Wyniki ACK: `OK`, `NOT_SERVICE`, `SENSOR_FAULT`, `TEMP_HIGH`, `STALE_NONCE`,
`OUT_OF_RANGE`, `BAD_CMD`.

Reguły w sterowniku, nie w GUI (ustalenie 2026-11-16) — przedtem web pilnował Serwisu tylko w przeglądarce, a w Serwisie
algorytm nie sprawdzał czujnika:
1. Bramka komend `core/node_commands` wspólna dla HTTP i ESP-NOW: grzałka / wentylator tylko w Serwisie (`NOT_SERVICE`,
   także HTTP 409); włączenie grzałki odrzucone przy awarii czujnika (`SENSOR_FAULT`) i powyżej progu `TEMP_HIGH`
   (`TEMP_HIGH`); wyłączenie zawsze; wentylator bez blokady czujnika.
2. Wykrywanie awarii czujnika także w Serwisie: zatrzask, grzałka OFF, buzzer (ręczny wentylator zostaje).
3. W Serwisie ręczna grzałka wyłączana powyżej progu `TEMP_HIGH` (bez flagi alarmu — alarmy temperatury liczy Auto).

## Energia ostatnich 24 h (termostat 2026-11-16)

Termostat FW 1.2.0 (`71e6dbf`, wygląd `8bbf647`): energia każdej pełnej godziny UTC w Wh w jednym z 24 slotów FRAM
(0x1BA0); suma ostatnich 24 pełnych godzin zmienia się raz na godzinę. Licznik impulsów z początku godziny jest
w FRAM, więc restart w trakcie godziny (OTA, północ, odzyskanie sprzętu) nie gubi energii. Udostępnione jako
`energy_24h_kwh` w `/api/status` i `/api/energy` oraz `energy_24h_wh` w `TH_STATUS`. Web GUI: znacznik „Last 24H”
w pionowym bloku obok temperatury (z grzałką, wentylatorem, alarmami); karta Energy usunięta.

W panelu: struktura `StatusBody` już ma pole (`17337e9`), listener wymaga pełnych 74 B (termostat < 1.2.0 byłby
odrzucany — nie dotyczy, termostat jest na 1.2.0). Brakuje modelu i wyświetlania (T6).

## Ekrany

- Kafelek L1 „Termostat”: temperatura (duża), linia 2: stan / „Serwis · Auto za N min”; kolor wg najgorszego alarmu,
  Serwis tylko kolorem (bez alarmu).
- Ekran L2: podsumowanie (status, pierwszy alarm, stan) · duża temperatura z grzałką i wentylatorem · rząd 1:
  Auto, Serwis, Wycisz alarm, Kasuj awarię czujnika · rząd 2 (aktywny tylko w Serwisie): Grzałka ON/OFF,
  Wentylator ON/OFF, ▼ % ▲.
  Zmiana 2026-11-27: „Wycisz alarm” i „Kasuj awarię” zawsze antracytowe z pomarańczową ramką (nieaktywne —
  przygaszony napis); podpowiedź „Ręczne sterowanie tylko w trybie Serwis” nad rzędem 2 usunięta.
- T6 (decyzja 2026-11-27): tylko na L2 — pod kontrolkami grzałki i wentylatora wiersz „Ostatnie 24 h: 1,23 kWh”
  (jak pionowy blok w web GUI); kafelek L1 bez zmian.
- Każdy przycisk: „wysłano” do ACK i następnego statusu, potem toast z wynikiem (jak dolewka).

## Alarmy na panelu

| Kod | Prio | Kasowanie |
|---|---|---|
| `SENSOR_FAULT` (latch) | P1 | „Kasuj awarię czujnika” (bez wyciszania) |
| `HW_FAULT` (latch: FRAM / RTC / Wi-Fi z fallbacku) | P1 | potwierdzenie w web GUI (bez wyciszania) |
| `TEMP_LOW`, `TEMP_HIGH` | P2 | auto; „Wycisz alarm” do końca epizodu |
| `HEATER_INEFFECTIVE` (trend) | P3 | auto; ostrzeżenie bez buzzera |
| `THERMO_OFFLINE` (panel) | P2 | auto po powrocie statusu |

## Zmiany w firmware termostatu

1. `src/network/espnow_panel.*` jak w dolewce: init po Wi-Fi, `WiFi.setSleep(false)`, kolejka RX, obsługa w `loop()`.
2. Komendy przez te same funkcje co handlery HTTP; `/api/system-toggle` dostaje `enabled=0|1` (idempotentnie, bez
   parametru przełącza jak dziś), wejście w Serwis wycisza buzzer jak dziś.
3. Bez zmian w web GUI (odmowa z bramki = HTTP 409, GUI po prostu odświeża stan).

Odłożone (jak przy dolewce): lampy liczą ramki termostatu (inny `magic`) jako błędne — `rx_bad` w web GUI lamp
rośnie o ~1 co 5 s. Poprawka w lampach (obcy `magic` ignorowany) — razem z kolejną zmianą w lampach.

## Etapy

| # | Etap | Repo | Kryterium |
|---|---|---|---|
| T0 | Plan, odpowiedzi na pytania, aktualizacja `docs/nodes/termostat.md` | panel | plan zaakceptowany |
| T1 | `TH_STATUS` w termostacie (tylko nadawanie) | termostat | ramki w logu panelu, `bad HMAC 0`, wartości = web GUI — ✅ 2026-11-15 (termostat FW 1.0.0 — pierwsza wersja w statusie, panel: listener + Serial `h`) |
| T2 | Ekrany w symulatorze (kafelek, L2, alarmy) | panel | układ zaakceptowany na PC — ✅ 2026-11-15 (temperatura 96 px w kolorze stanu, kontrolki grzałki / wentylatora, rząd sterowania ręcznego tylko w Serwisie) |
| T3 | Adapter `src/thermo/` + dane na żywo, `THERMO_OFFLINE` | panel | stan zgodny z web GUI, alarm po odłączeniu; pamięć (Serial `i`) po dodaniu czcionki 96 px — ✅ 2026-11-16 (panel FW 0.9.0; heap internal 82,5 KB wolne, min 77,3 KB; alarm HW termostatu jako P1 na pasku, znika po Acknowledge) |
| T4 | `TH_CMD` / `TH_ACK` w termostacie + klawisze testowe Serial panelu | termostat + panel | komendy, powtórka bez ponownego wykonania, `STALE_NONCE` — ✅ 2026-11-16 (termostat FW 1.1.0, panel FW 0.10.0; reguły bezpieczeństwa w sterowniku, patrz Transport) |
| T5 | Sterowanie z ekranu | panel | macierz testów niżej — ✅ 2026-11-16 (panel FW 0.11.0) |
| T6 | Energia 24 h: model (`energy_24h_wh`), wiersz na L2 w symulatorze, potem na sprzęcie | panel | wartość = „Last 24H” w web GUI; rośnie / zmienia się co pełną godzinę i nie spada po restarcie termostatu (log `EnergyMeter: last 24 h … Wh`) |

## Testy (T5)

| Scenariusz | Oczekiwane | Wynik |
|---|---|---|
| Auto → Serwis → Auto | zmiana < 1 s, web GUI zgodne, odliczanie widoczne, buzzer cichnie po wejściu w Serwis | ✅ sprzęt |
| Grzałka / wentylator ręcznie w Serwisie | stan zgodny z web GUI, ▼▲ co 5 % | ✅ sprzęt |
| Sterowanie ręczne w Auto | przyciski wyszarzone z podpowiedzią | ✅ sprzęt |
| Wycisz alarm (`TEMP_LOW` / `TEMP_HIGH`) | buzzer cichnie, alarm zostaje na pasku; nowe wystąpienie znów dzwoni; przy innych alarmach przycisk nieaktywny | ⚠ tylko symulator + `ALARM_MUTE` z Serial (T4) — na sprzęcie przy pierwszym prawdziwym alarmie |
| Awaria czujnika → kasowanie | P1 na pasku, dialog, latch skasowany (albo wraca, gdy czujnik dalej nie działa) | ⚠ tylko symulator + `SENSOR_RESET` z Serial (T4) — na sprzęcie przy okazji (odpięcie czujnika) |
| Termostat offline | `THERMO_OFFLINE` ≤ 15 s, sterowanie zablokowane | ✅ sprzęt |

## Pytania

1. ~~Wyciszanie / zasada alarmów~~ (2026-11-15): alarm wymagający interwencji zatrzaśnięty, bez wyciszania
   (`SENSOR_FAULT`, `HW_FAULT`); wyciszalne tylko samoczynnie mijające `TEMP_LOW` / `TEMP_HIGH`. Trend grzałki to
   ostrzeżenie bez buzzera (problemy z konfiguracją / mocą grzałki; zbiornik chronią `TEMP_LOW` / `TEMP_HIGH`).
   Zmiany w firmware termostatu zrobione przed T1.
2. ~~Temperatura zadana~~ (2026-11-15): nie pokazujemy — tylko odczyt temperatury; kontrolki grzałki i wentylatora
   zawsze widoczne.
3. ~~Sterowanie ręczne~~ (2026-11-15): bez dialogu (tylko w Serwisie).
4. ~~`SERVICE_MODE`~~ (2026-11-15): tylko kolor kafelka, nie alarm.
5. ~~Energia 24 h~~ (2026-11-27): tylko na ekranie termostatu (L2), kafelek L1 bez zmian.
