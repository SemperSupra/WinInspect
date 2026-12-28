#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <string_view>

namespace wininspect_gui {
enum class UiLanguage { English, German, Thai };
enum class UiTextOrigin { Authored, Reported };

inline UiLanguage language_for_locale(std::wstring_view locale) noexcept {
  if (locale.size() >= 2) {
    const auto first = locale[0], second = locale[1];
    const bool boundary = locale.size() == 2 || locale[2] == L'-' || locale[2] == L'_';
    if (boundary && (first == L'd' || first == L'D') && (second == L'e' || second == L'E')) return UiLanguage::German;
    if (boundary && (first == L't' || first == L'T') && (second == L'h' || second == L'H')) return UiLanguage::Thai;
  }
  return UiLanguage::English;
}

struct UiText { const wchar_t* english; const wchar_t* german; const wchar_t* thai; };
// This catalog covers the active observation workflow. Protocol keys, daemon
// data and product names are not translated. Missing authored text falls back
// to English; full linguistic/AT acceptance remains an explicit release gate.
inline constexpr UiText ui_texts[] = {
  {L"Observation recovery", L"Behebung des Beobachtungsfehlers", L"การแก้ไขข้อผิดพลาดในการตรวจสอบ"},
  {L"No observation failure", L"Kein Beobachtungsfehler", L"ไม่มีข้อผิดพลาดในการตรวจสอบ"},
  {L"Cannot reach the local daemon. Start it with the approved configuration, then choose Connect.", L"Der lokale Daemon ist nicht erreichbar. Mit der freigegebenen Konfiguration starten und dann Verbinden wählen.", L"ติดต่อเดมอนในเครื่องไม่ได้ เริ่มเดมอนด้วยการตั้งค่าที่อนุมัติแล้ว จากนั้นเลือกเชื่อมต่อ"},
  {L"Access to the daemon was refused. Check its configured permissions before connecting again.", L"Zugriff auf den Daemon verweigert. Die konfigurierten Berechtigungen vor dem erneuten Verbinden prüfen.", L"การเข้าถึงเดมอนถูกปฏิเสธ ตรวจสอบสิทธิ์ที่ตั้งไว้ก่อนเชื่อมต่ออีกครั้ง"},
  {L"The daemon and this client are incompatible. Start the daemon from the same WinInspect package, then choose Connect.", L"Daemon und Client sind nicht kompatibel. Den Daemon aus demselben WinInspect-Paket starten und dann Verbinden wählen.", L"เดมอนและไคลเอนต์นี้เข้ากันไม่ได้ เริ่มเดมอนจากแพ็กเกจ WinInspect เดียวกัน จากนั้นเลือกเชื่อมต่อ"},
  {L"The daemon returned an invalid observation. Check the client and daemon versions in Diagnostics.", L"Der Daemon hat ungültige Beobachtungsdaten geliefert. Client- und Daemon-Version unter Diagnose prüfen.", L"เดมอนส่งข้อมูลการตรวจสอบที่ไม่ถูกต้อง ตรวจสอบรุ่นของไคลเอนต์และเดมอนในการวินิจฉัย"},
  {L"The connection was interrupted or timed out. The observation was not verified. Choose Connect for a fresh snapshot.", L"Verbindung unterbrochen oder Zeitlimit erreicht. Die Beobachtung ist unbestätigt. Für einen neuen Snapshot Verbinden wählen.", L"การเชื่อมต่อขาดหายหรือหมดเวลา ยังยืนยันข้อมูลการตรวจสอบไม่ได้ เลือกเชื่อมต่อเพื่อสร้างสแนปช็อตใหม่"},
  {L"This snapshot is no longer available. Choose Refresh, then select the window again.", L"Dieser Snapshot ist nicht mehr verfügbar. Aktualisieren wählen und das Fenster erneut auswählen.", L"สแนปช็อตนี้ไม่พร้อมใช้งานแล้ว เลือกรีเฟรชแล้วเลือกหน้าต่างอีกครั้ง"},
  {L"The daemon reached an observation limit. Wait for current observations to finish, then choose Refresh.", L"Der Daemon hat ein Beobachtungslimit erreicht. Laufende Beobachtungen abwarten und dann Aktualisieren wählen.", L"เดมอนถึงขีดจำกัดการตรวจสอบแล้ว รอให้การตรวจสอบปัจจุบันเสร็จสิ้นแล้วเลือกรีเฟรช"},
  {L"This client could not prepare the observation request. Open Diagnostics and report the client version.", L"Der Client konnte die Beobachtungsanfrage nicht vorbereiten. Diagnose öffnen und die Client-Version melden.", L"ไคลเอนต์นี้เตรียมคำขอตรวจสอบไม่ได้ เปิดการวินิจฉัยแล้วรายงานรุ่นของไคลเอนต์"},
  {L"Observation cancelled.", L"Beobachtung abgebrochen.", L"ยกเลิกการตรวจสอบแล้ว"},
  {L"Observation failed. Open Diagnostics for the client and daemon details.", L"Beobachtung fehlgeschlagen. Diagnose für Details zu Client und Daemon öffnen.", L"การตรวจสอบล้มเหลว เปิดการวินิจฉัยเพื่อดูรายละเอียดไคลเอนต์และเดมอน"},
  {L"Inspection queued; waiting for the current observation.", L"Untersuchung vorgemerkt; die aktuelle Beobachtung wird noch abgeschlossen.", L"รอตรวจสอบรายการที่เลือกเมื่อการตรวจสอบปัจจุบันเสร็จสิ้น"},
  {L"Refresh queued; waiting for the current observation.", L"Aktualisierung vorgemerkt; die aktuelle Beobachtung wird noch abgeschlossen.", L"รอรีเฟรชเมื่อการตรวจสอบปัจจุบันเสร็จสิ้น"},
  {L"No observed windows. Refresh to check again.", L"Keine Fenster beobachtet. Zum erneuten Prüfen aktualisieren.", L"ไม่พบหน้าต่าง เลือกรีเฟรชเพื่อตรวจสอบอีกครั้ง"},
  {L"No matching windows. Change or clear Find.", L"Keine passenden Fenster. Suchbegriff ändern oder löschen.", L"ไม่พบหน้าต่างที่ตรงกัน เปลี่ยนหรือล้างข้อความค้นหา"},
  {L"&Connect", L"&Verbinden", L"เชื่อมต่อ (&C)"},
  {L"Connect", L"Verbinden", L"เชื่อมต่อ"},
  {L"&Find:", L"&Suchen:", L"ค้นหา (&F):"},
  {L"Find:", L"Suchen:", L"ค้นหา:"},
  {L"Inspect", L"Untersuchen", L"ตรวจสอบ"},
  {L"Processes", L"Prozesse", L"กระบวนการ"},
  {L"Activity", L"Aktivität", L"กิจกรรม"},
  {L"Diagnostics", L"Diagnose", L"การวินิจฉัย"},
  {L"Settings", L"Einstellungen", L"การตั้งค่า"},
  {L"&Refresh", L"A&ktualisieren", L"รีเฟรช (&R)"},
  {L"Refresh", L"Aktualisieren", L"รีเฟรช"},
  {L"Window hierarchy", L"Fensterhierarchie", L"ลำดับชั้นของหน้าต่าง"},
  {L"Selected window properties", L"Eigenschaften des ausgewählten Fensters", L"คุณสมบัติของหน้าต่างที่เลือก"},
  {L"Property", L"Eigenschaft", L"คุณสมบัติ"},
  {L"Value", L"Wert", L"ค่า"},
  {L"Appearance", L"Darstellung", L"รูปลักษณ์"},
  {L"S&ystem", L"S&ystem", L"ตามระบบ (&Y)"},
  {L"&System", L"S&ystem", L"ตามระบบ (&Y)"},
  {L"&Light", L"He&ll", L"สว่าง (&L)"},
  {L"Da&rk", L"Du&nkel", L"มืด (&R)"},
  {L"&Dark", L"Du&nkel", L"มืด (&R)"},
  {L"Automatically refresh &when idle", L"Bei Leerlauf automatisch a&ktualisieren", L"รีเฟรชอัตโนมัติเมื่อไม่ได้ใช้งาน (&W)"},
  {L"Activity (last 100 entries)", L"Aktivität (letzte 100 Einträge)", L"กิจกรรม (100 รายการล่าสุด)"},
  {L"C&lear", L"&Leeren", L"ล้าง (&L)"},
  {L"Clear", L"Leeren", L"ล้าง"},
  {L"&Start live events", L"Live-Ereignisse &starten", L"เริ่มเหตุการณ์สด (&S)"},
  {L"&Stop live events", L"Live-Ereignisse &stoppen", L"หยุดเหตุการณ์สด (&S)"},
  {L"Event history", L"Ereignisverlauf", L"ประวัติเหตุการณ์"},
  {L"Local and native event receipt history", L"Verlauf lokaler und empfangener Ereignisse", L"ประวัติเหตุการณ์ในเครื่องและเหตุการณ์ที่ได้รับ"},
  {L"Received", L"Empfangen", L"เวลาที่ได้รับ"},
  {L"Outcome", L"Ergebnis", L"ผลลัพธ์"},
  {L"Client and daemon diagnostics", L"Client- und Daemon-Diagnose", L"การวินิจฉัยไคลเอนต์และเดมอน"},
  {L"Query &daemon", L"Daemon ab&fragen", L"สอบถามเดมอน (&Q)"},
  {L"Query daemon", L"Daemon abfragen", L"สอบถามเดมอน"},
  {L"Diagnostic values", L"Diagnosewerte", L"ค่าการวินิจฉัย"},
  {L"Client and reported daemon diagnostics", L"Client- und gemeldete Daemon-Diagnose", L"การวินิจฉัยไคลเอนต์และข้อมูลที่เดมอนรายงาน"},
  {L"Observed processes", L"Beobachtete Prozesse", L"กระบวนการที่ตรวจพบ"},
  {L"Name", L"Name", L"ชื่อ"},
  {L"Memory", L"Speicher", L"หน่วยความจำ"},
  {L"Not reported", L"Nicht gemeldet", L"ไม่มีรายงาน"},
  {L"Stat&us", L"Stat&us", L"สถานะ (&U)"},
  {L"Initializing...", L"Wird initialisiert…", L"กำลังเริ่มต้น…"},
  {L"&View", L"&Ansicht", L"มุมมอง (&V)"},
  {L"&Help", L"&Hilfe", L"วิธีใช้ (&H)"},
  {L"&Keyboard help\tF1", L"&Tastaturhilfe\tF1", L"วิธีใช้แป้นพิมพ์ (&K)\tF1"},
  {L"&About WinInspect", L"&Über WinInspect", L"เกี่ยวกับ WinInspect (&A)"},
  {L"Lan&guage", L"Spra&che", L"ภาษา (&G)"},
  {L"Local observation received", L"Lokale Beobachtung empfangen", L"ได้รับข้อมูลการตรวจสอบในเครื่องแล้ว"},
  {L"No verified connection", L"Keine bestätigte Verbindung", L"ยังไม่มีการเชื่อมต่อที่ยืนยันแล้ว"},
  {L"Searching current snapshot...", L"Aktueller Snapshot wird durchsucht…", L"กำลังค้นหาในสแนปช็อตปัจจุบัน…"},
  {L"Observing local desktop...", L"Lokaler Desktop wird beobachtet…", L"กำลังตรวจสอบเดสก์ท็อปในเครื่อง…"},
  {L"Refreshing process observations...", L"Prozessbeobachtungen werden aktualisiert…", L"กำลังรีเฟรชข้อมูลกระบวนการ…"},
  {L"Process observation not yet available", L"Prozessbeobachtung noch nicht verfügbar", L"ยังไม่มีข้อมูลการตรวจสอบกระบวนการ"},
  {L"Observed processes (snapshot)", L"Beobachtete Prozesse (Snapshot)", L"กระบวนการที่ตรวจพบ (สแนปช็อต)"},
  {L"Process observation unavailable; Connect to retry", L"Prozessbeobachtung nicht verfügbar; zum Wiederholen Verbinden wählen", L"ไม่มีข้อมูลกระบวนการ เลือกเชื่อมต่อเพื่อลองอีกครั้ง"},
  {L"Daemon unavailable or observation rejected. Connect to retry.", L"Daemon nicht verfügbar oder Beobachtung abgelehnt. Zum Wiederholen Verbinden wählen.", L"เดมอนไม่พร้อมใช้งานหรือการตรวจสอบถูกปฏิเสธ เลือกเชื่อมต่อเพื่อลองอีกครั้ง"},
  {L"Select a window to inspect", L"Ein Fenster zum Untersuchen auswählen", L"เลือกหน้าต่างที่จะตรวจสอบ"},
  {L"Windows observed; process list unavailable", L"Fenster beobachtet; Prozessliste nicht verfügbar", L"ตรวจพบหน้าต่าง แต่ไม่มีรายการกระบวนการ"},
  {L"Inspecting selected snapshot...", L"Ausgewählter Snapshot wird untersucht…", L"กำลังตรวจสอบสแนปช็อตที่เลือก…"},
  {L"Snapshot details (not live action authority)", L"Snapshot-Details (keine Berechtigung für Live-Aktionen)", L"รายละเอียดสแนปช็อต (ไม่ได้ให้สิทธิ์ดำเนินการจริง)"},
  {L"Selection unavailable; refresh and select again", L"Auswahl nicht verfügbar; aktualisieren und erneut auswählen", L"รายการที่เลือกไม่พร้อมใช้งาน โปรดรีเฟรชแล้วเลือกอีกครั้ง"},
  {L"Unable to start observation; retry", L"Beobachtung konnte nicht gestartet werden; erneut versuchen", L"เริ่มการตรวจสอบไม่ได้ โปรดลองอีกครั้ง"},
  {L"Unable to inspect selection; retry", L"Auswahl konnte nicht untersucht werden; erneut versuchen", L"ตรวจสอบรายการที่เลือกไม่ได้ โปรดลองอีกครั้ง"},
  {L"Observation failed; retry", L"Beobachtung fehlgeschlagen; erneut versuchen", L"การตรวจสอบล้มเหลว โปรดลองอีกครั้ง"},
  {L"Partial window results; refine search or refresh", L"Unvollständige Fensterergebnisse; Suche eingrenzen oder aktualisieren", L"ผลลัพธ์หน้าต่างไม่ครบ โปรดจำกัดการค้นหาหรือรีเฟรช"},
  {L"No matching windows", L"Keine passenden Fenster", L"ไม่พบหน้าต่างที่ตรงกัน"},
  {L"Select a matching window", L"Ein passendes Fenster auswählen", L"เลือกหน้าต่างที่ตรงกัน"},
  {L"No observed windows", L"Keine beobachteten Fenster", L"ไม่พบหน้าต่างจากการตรวจสอบ"},
  {L"Client version", L"Client-Version", L"รุ่นไคลเอนต์"},
  {L"Client runtime", L"Client-Laufzeitumgebung", L"สภาพแวดล้อมรันไทม์ของไคลเอนต์"},
  {L"Transport", L"Transport", L"ช่องทางการเชื่อมต่อ"},
  {L"Local named pipe; no remote endpoint", L"Lokale Named Pipe; kein entfernter Endpunkt", L"Named pipe ในเครื่อง ไม่มีปลายทางระยะไกล"},
  {L"Expected wire version", L"Erwartete Protokollversion", L"รุ่นโปรโตคอลที่คาดหวัง"},
  {L"Observation", L"Beobachtung", L"การตรวจสอบ"},
  {L"Refresh attempts", L"Aktualisierungsversuche", L"จำนวนครั้งที่พยายามรีเฟรช"},
  {L"Successful refreshes", L"Erfolgreiche Aktualisierungen", L"จำนวนครั้งที่รีเฟรชสำเร็จ"},
  {L"Last completed refresh", L"Letzte abgeschlossene Aktualisierung", L"การรีเฟรชที่เสร็จสมบูรณ์ล่าสุด"},
  {L"Automatic refresh", L"Automatische Aktualisierung", L"การรีเฟรชอัตโนมัติ"},
  {L"Daemon diagnostics", L"Daemon-Diagnose", L"การวินิจฉัยเดมอน"},
  {L"Snapshot received; live authority unverified", L"Snapshot empfangen; Live-Berechtigung nicht bestätigt", L"ได้รับสแนปช็อตแล้ว แต่ยังไม่ยืนยันสิทธิ์ดำเนินการจริง"},
  {L"No verified current observation", L"Keine bestätigte aktuelle Beobachtung", L"ยังไม่มีข้อมูลการตรวจสอบปัจจุบันที่ยืนยันแล้ว"},
  {L"Enabled when idle", L"Bei Leerlauf aktiviert", L"เปิดใช้เมื่อไม่ได้ใช้งาน"},
  {L"Disabled", L"Deaktiviert", L"ปิดใช้"},
  {L"Unavailable", L"Nicht verfügbar", L"ไม่พร้อมใช้งาน"},
  {L"Not yet measured", L"Noch nicht gemessen", L"ยังไม่ได้วัด"},
  {L"Not requested", L"Nicht angefordert", L"ยังไม่ได้ร้องขอ"},
  {L"Querying daemon...", L"Daemon wird abgefragt…", L"กำลังสอบถามเดมอน…"},
  {L"Observer busy; query again when complete", L"Beobachtung läuft; nach Abschluss erneut abfragen", L"กำลังตรวจสอบ โปรดสอบถามอีกครั้งเมื่อเสร็จสิ้น"},
  {L"Unable to start diagnostic query", L"Diagnoseabfrage konnte nicht gestartet werden", L"เริ่มการสอบถามข้อมูลวินิจฉัยไม่ได้"},
  {L"Observation received; not authority to act", L"Beobachtung empfangen; keine Handlungsberechtigung", L"ได้รับข้อมูลการตรวจสอบแล้ว แต่ไม่ได้ให้สิทธิ์ดำเนินการ"},
  {L"Daemon diagnostic unavailable or rejected", L"Daemon-Diagnose nicht verfügbar oder abgelehnt", L"ข้อมูลวินิจฉัยเดมอนไม่พร้อมใช้งานหรือถูกปฏิเสธ"},
  {L"Not current after refresh; query daemon again", L"Nach Aktualisierung nicht mehr aktuell; Daemon erneut abfragen", L"ข้อมูลไม่เป็นปัจจุบันหลังรีเฟรช โปรดสอบถามเดมอนอีกครั้ง"},
  {L"Native event observation not started", L"Beobachtung nativer Ereignisse nicht gestartet", L"ยังไม่ได้เริ่มตรวจสอบเหตุการณ์ของระบบ"},
  {L"Stopped when leaving Activity; start a new observation when ready", L"Beim Verlassen von Aktivität gestoppt; bei Bedarf neue Beobachtung starten", L"หยุดเมื่อออกจากกิจกรรม เริ่มการตรวจสอบใหม่เมื่อพร้อม"},
  {L"Stopped for desktop refresh; start a new observation when ready", L"Für Desktop-Aktualisierung gestoppt; bei Bedarf neue Beobachtung starten", L"หยุดเพื่อรีเฟรชเดสก์ท็อป เริ่มการตรวจสอบใหม่เมื่อพร้อม"},
  {L"Stopped; history retained, no resume claim", L"Gestoppt; Verlauf bleibt erhalten, keine lückenlose Fortsetzung zugesichert", L"หยุดแล้ว เก็บประวัติไว้ แต่ไม่รับรองการดำเนินต่ออย่างต่อเนื่อง"},
  {L"Connect to refresh the desktop before starting a new event stream", L"Vor neuem Ereignisstrom Verbinden wählen, um den Desktop zu aktualisieren", L"เลือกเชื่อมต่อเพื่อรีเฟรชเดสก์ท็อปก่อนเริ่มรับเหตุการณ์ชุดใหม่"},
  {L"Observer busy; retry Start when idle", L"Beobachtung läuft; Start bei Leerlauf erneut versuchen", L"กำลังตรวจสอบ โปรดลองเริ่มอีกครั้งเมื่อว่าง"},
  {L"Opening native read-only event stream...", L"Nativer Ereignisstrom wird schreibgeschützt geöffnet…", L"กำลังเปิดช่องรับเหตุการณ์ของระบบแบบอ่านอย่างเดียว…"},
  {L"Unable to start event observation; refresh required", L"Ereignisbeobachtung konnte nicht gestartet werden; Aktualisierung erforderlich", L"เริ่มตรวจสอบเหตุการณ์ไม่ได้ ต้องรีเฟรชก่อน"},
  {L"Native event observation lost or rejected; history may be incomplete", L"Native Ereignisbeobachtung unterbrochen oder abgelehnt; Verlauf möglicherweise unvollständig", L"การตรวจสอบเหตุการณ์ขาดหายหรือถูกปฏิเสธ ประวัติอาจไม่ครบ"},
  {L"Event gap, restart, refusal or transport failure; refresh and start again", L"Ereignislücke, Neustart, Ablehnung oder Transportfehler; aktualisieren und erneut starten", L"เหตุการณ์ขาดหาย มีการเริ่มใหม่ ถูกปฏิเสธ หรือการเชื่อมต่อล้มเหลว โปรดรีเฟรชและเริ่มอีกครั้ง"},
  {L"Native event stream opened at current offset (no backlog claim)", L"Nativer Ereignisstrom ab aktueller Position geöffnet (kein Rückstand zugesichert)", L"เปิดช่องรับเหตุการณ์ที่ตำแหน่งปัจจุบันแล้ว (ไม่รับรองเหตุการณ์ย้อนหลัง)"},
  {L"Native read-only events active; no target or control authority", L"Native Ereignisbeobachtung aktiv; keine Ziel- oder Steuerberechtigung", L"กำลังรับเหตุการณ์แบบอ่านอย่างเดียว ไม่ได้ให้สิทธิ์เลือกเป้าหมายหรือควบคุม"},
  {L"Desktop refreshed; start a new event observation when ready", L"Desktop aktualisiert; bei Bedarf neue Ereignisbeobachtung starten", L"รีเฟรชเดสก์ท็อปแล้ว เริ่มตรวจสอบเหตุการณ์ชุดใหม่เมื่อพร้อม"},
  {L"Daemon diagnostic received", L"Daemon-Diagnose empfangen", L"ได้รับข้อมูลวินิจฉัยเดมอนแล้ว"},
  {L"Daemon diagnostic unavailable", L"Daemon-Diagnose nicht verfügbar", L"ข้อมูลวินิจฉัยเดมอนไม่พร้อมใช้งาน"},
  {L"Window and process observation received", L"Fenster- und Prozessbeobachtung empfangen", L"ได้รับข้อมูลหน้าต่างและกระบวนการแล้ว"},
  {L"Windows observed; processes unavailable", L"Fenster beobachtet; Prozesse nicht verfügbar", L"ตรวจพบหน้าต่าง แต่ไม่มีข้อมูลกระบวนการ"},
  {L"Observation unavailable or rejected", L"Beobachtung nicht verfügbar oder abgelehnt", L"ข้อมูลการตรวจสอบไม่พร้อมใช้งานหรือถูกปฏิเสธ"},
  {L"Snapshot details received (not live action authority)", L"Snapshot-Details empfangen (keine Live-Handlungsberechtigung)", L"ได้รับรายละเอียดสแนปช็อตแล้ว (ไม่ได้ให้สิทธิ์ดำเนินการจริง)"},
  {L"Selected snapshot details unavailable", L"Details des ausgewählten Snapshots nicht verfügbar", L"ไม่มีรายละเอียดสแนปช็อตที่เลือก"},
  {L"Unable to start observation", L"Beobachtung konnte nicht gestartet werden", L"เริ่มการตรวจสอบไม่ได้"},
  {L"WinInspect keyboard help", L"WinInspect-Tastaturhilfe", L"วิธีใช้แป้นพิมพ์ของ WinInspect"},
  {L"Windows contrast theme is active and overrides the selected appearance. Preferences apply to this session only.", L"Das Windows-Kontrastdesign ist aktiv und hat Vorrang vor der gewählten Darstellung. Einstellungen gelten nur für diese Sitzung.", L"ธีมคอนทราสต์ของ Windows ทำงานอยู่และมีผลเหนือรูปลักษณ์ที่เลือก การตั้งค่าใช้กับเซสชันนี้เท่านั้น"},
  {L"Preferences apply to this session only. Windows contrast themes take precedence. Automatic refresh is off by default and pauses while you read or select an observation. Use F1 for keyboard help.", L"Einstellungen gelten nur für diese Sitzung. Windows-Kontrastdesigns haben Vorrang. Automatische Aktualisierung ist standardmäßig aus und pausiert beim Lesen oder Auswählen. F1 öffnet die Tastaturhilfe.", L"การตั้งค่าใช้กับเซสชันนี้เท่านั้น ธีมคอนทราสต์ของ Windows มีผลก่อน การรีเฟรชอัตโนมัติปิดอยู่ตามค่าเริ่มต้น และจะหยุดชั่วคราวขณะอ่านหรือเลือกรายการ กด F1 เพื่อดูวิธีใช้แป้นพิมพ์"},
};

inline std::wstring_view localized_text(std::wstring_view english, UiLanguage language) noexcept {
  if (language == UiLanguage::English) return english;
  for (const auto& text : ui_texts)
    if (english == text.english)
      return language == UiLanguage::German ? text.german : text.thai;
  return english;
}
// Source provenance is explicit: arbitrary reported values must not become
// translations merely because they happen to equal an authored catalog key.
inline std::wstring_view display_text(std::wstring_view text, UiLanguage language,
                                     UiTextOrigin origin) noexcept {
  return origin == UiTextOrigin::Reported ? text : localized_text(text, language);
}

inline const wchar_t* keyboard_help(UiLanguage language) noexcept {
  if (language == UiLanguage::German)
    return L"Mit dem freigegebenen lokalen Daemon verbinden, dann einen Snapshot untersuchen.\n"
        L"Mit Suchen Fenster filtern, ein Fenster auswählen und seine Eigenschaften lesen.\n\n"
        L"Tab / Umschalt+Tab: nächstes / vorheriges Steuerelement\n"
        L"F6 / Umschalt+F6: Werkzeugleiste, Arbeitsbereiche, Inhalt, Status\n"
        L"Strg+Tab / Strg+Umschalt+Tab: nächster / vorheriger Arbeitsbereich\n"
        L"Pfeiltasten: Arbeitsbereiche, Bäume und Listen navigieren\n"
        L"Leertaste: fokussierte Schaltfläche oder Kontrollkästchen betätigen\n"
        L"Strg+F: Suchen fokussieren\nF5 oder Strg+R: Beobachtung aktualisieren\n"
        L"Alt: Menüzugriffstasten anzeigen; Alt+F4: schließen\n\n"
        L"Status ist in jedem Arbeitsbereich verfügbar. Automatische Aktualisierung ist standardmäßig aus; "
        L"bei Bedarf in Einstellungen aktivieren. Ein Snapshot erteilt keine Handlungsberechtigung.";
  if (language == UiLanguage::Thai)
    return L"เชื่อมต่อกับเดมอนในเครื่องที่ได้รับอนุญาต แล้วตรวจสอบสแนปช็อต\n"
        L"ใช้ค้นหาเพื่อกรองหน้าต่าง เลือกหน้าต่าง แล้วอ่านคุณสมบัติ\n\n"
        L"Tab / Shift+Tab: ตัวควบคุมถัดไป / ก่อนหน้า\n"
        L"F6 / Shift+F6: แถบเครื่องมือ พื้นที่ทำงาน เนื้อหา สถานะ\n"
        L"Ctrl+Tab / Ctrl+Shift+Tab: พื้นที่ทำงานถัดไป / ก่อนหน้า\n"
        L"ปุ่มลูกศร: เลื่อนในพื้นที่ทำงาน ลำดับชั้น และรายการ\n"
        L"Space: ใช้ปุ่มหรือช่องทำเครื่องหมายที่มีโฟกัส\n"
        L"Ctrl+F: ไปที่ค้นหา\nF5 หรือ Ctrl+R: รีเฟรชข้อมูลการตรวจสอบ\n"
        L"Alt: แสดงปุ่มลัดเมนู; Alt+F4: ปิด\n\n"
        L"อ่านสถานะได้จากทุกพื้นที่ทำงาน การรีเฟรชอัตโนมัติปิดอยู่ตามค่าเริ่มต้น "
        L"เปิดได้ในเมนูการตั้งค่า สแนปช็อตไม่ได้ให้สิทธิ์ดำเนินการ";
  return L"Connect to the approved local daemon, then inspect a snapshot.\n"
      L"Use Find to filter windows, select a window, then read its properties.\n\n"
      L"Tab / Shift+Tab: next / previous control\n"
      L"F6 / Shift+F6: toolbar, workspaces, content, status\n"
      L"Ctrl+Tab / Ctrl+Shift+Tab: next / previous workspace\n"
      L"Arrow keys: navigate workspace choices, trees and lists\n"
      L"Space: activate a focused button or checkbox\n"
      L"Ctrl+F: focus Find\nF5 or Ctrl+R: refresh the observation\n"
      L"Alt: show menu access keys; Alt+F4: close\n\n"
      L"Status remains available in every workspace. Automatic refresh is off by default; "
      L"enable it in Settings when needed. A snapshot does not grant permission to act.";
}
} // namespace wininspect_gui
