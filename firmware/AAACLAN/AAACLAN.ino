/*
  ==========================================================================
   AAACLAN - Program Robot (ESP32 DevKit)          GARUDA Operation - Tim 16
  ==========================================================================

  CARA KERJA (sesuai aturan QC: kontrol lewat server, bukan langsung ke ESP32)
    Dashboard HP --perintah--> Firebase TIM (/kontrol) --streaming--> Robot
    Robot --status tiap 1 dtk--> Firebase TIM (/status) --> Dashboard HP
    Robot --{"hotspot":true,"suhu":..} saat suhu >= 45 C--> Firebase PANITIA (team16)

  WIFI (WiFi Manager, hotspot bisa diganti tanpa mengubah program)
    - Robot mencoba hotspot tersimpan 20 detik. Gagal -> WiFi "AAACLAN-SETUP"
      (sandi 8karakter). Sambungkan HP, buka 192.168.4.1, pilih hotspot, Save.
    - Ganti hotspot walau yang lama masih ada:
        * dashboard -> LOG -> GANTI WIFI ROBOT, atau
        * tahan tombol BOOT dalam 3 detik pertama setelah robot menyala.

  SAMBUNGAN PIN
    Servo lengan 32 | Servo capit 4
    Motor: ENA 12, IN1 33, IN2 14, IN3 25, IN4 26, ENB 27
    microSD: CS 15, MOSI 23, MISO 19, SCK 18
    RTC DS3231: SDA 21, SCL 22  |  MLX90614: SDA 16, SCL 17

  ISI PROGRAM (urutan)
    1. Pengaturan (Firebase, WiFi, pin, motor, servo, SD)
    2. setup()  : sensor, servo, motor, SD, WiFi Manager, tugas Firebase
    3. loop()   : jalankan perintah, baca suhu + checkpoint, status, SD,
                  pengaman motor, gerak servo
    4. Perintah dari dashboard  (terapkanPerintah)
    5. Status untuk dashboard   (susunStatus)
    6. Servo, file SD, log
    7. Firebase: kirim data & dengar perintah (berjalan di inti CPU 0)
    8. Catat suhu & gerak motor

  Library tambahan (Library Manager): WiFiManager (tzapu), Adafruit MLX90614,
  RTClib, ESP32Servo.
  Arduino IDE: Board "ESP32 Dev Module", Partition Scheme "Huge APP (3MB No OTA)".
*/
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <RTClib.h>
#include <Adafruit_MLX90614.h>
#include <SPI.h>
#include <SD.h>
#include <ESP32Servo.h>
#include <Preferences.h>

RTC_DS3231 rtc;
TwoWire I2C_MLX = TwoWire(1);
Adafruit_MLX90614 mlx = Adafruit_MLX90614();
Servo servoLengan;
Servo servoCapit;

// ==================== FIREBASE ====================
// 1) Firebase TIM (milik sendiri): perintah kontrol & status robot
//      /kontrol  <- ditulis dashboard, dibaca robot
//      /status   <- ditulis robot, dibaca dashboard
const char* fbHost = "YOUR-PROJECT-default-rtdb.asia-southeast1.firebasedatabase.app";
const char* fbTim  = "";                    // node utama (kosong = langsung di akar database)
const unsigned long jedaStatus = 1000;      // kirim status tiap 1 detik

// 2) Firebase PANITIA (server penilaian). Nomor urut main 16 -> team16
//    Robot HANYA mengirim saat suhu >= suhuCheckpoint (45 C):
//    {"hotspot":true,"suhu":xx.x}  -> dicoba ulang tiap jedaUlangPanitia
//    sampai berhasil masuk, lalu berhenti. Sebelum itu tidak mengirim apa pun.
const char* panitiaURL =
  "https://garudaoperationiot-default-rtdb.asia-southeast1.firebasedatabase.app/missions/team16.json";
const unsigned long jedaUlangPanitia = 3000;   // coba ulang tiap 3 detik kalau gagal

// CHECKPOINT: suhu >= angka ini -> "hotspot":true
const float suhuCheckpoint = 45.0;

// ==================== WIFI MANAGER ====================
const char* namaPortal  = "AAACLAN-SETUP";   // WiFi pengaturan
const char* sandiPortal = "8karakter";
const int   pinTombolWiFi = 0;               // tombol BOOT di board ESP32

// ==================== PIN ====================
const int CS_PIN = 15;          // microSD
const int pinServoLengan = 32;
const int pinServoCapit = 4;
const int ENA = 12;
const int in1 = 33;
const int in2 = 14;
const int in3 = 25;
const int in4 = 26;
const int ENB = 27;

// ==================== MOTOR ====================
const int kecepatanPelan = 100;
const int kecepatanSedang = 140;
const int kecepatanCepat = 200;
int kecepatan = kecepatanSedang;
// Koreksi jalan lurus (persen, 100 = normal), DIPISAH untuk maju & mundur
//   Robot belok ke KIRI  -> kecilkan persenKanan... (atau naikkan persenKiri...)
//   Robot belok ke KANAN -> kecilkan persenKiri...  (atau naikkan persenKanan...)
const int persenKiriMaju    = 85;
const int persenKananMaju   = 100;
const int persenKiriMundur  = 85;
const int persenKananMundur = 100;

// Pengaman: perintah lewat internet lebih lambat, jadi batas diam dibuat 1 detik.
// Dashboard mengirim ulang perintah tiap 0,3 detik selama tombol ditahan.
const int batasDiam = 1000;
unsigned long waktuPerintahMotor = 0;
bool motorJalan = false;
char perintahMotor = 'S';
int64_t nomorGerakTerakhir = 0;   // nomor urut perintah gerak (yang lama diabaikan)

// ==================== SERVO ====================
int sudutLenganNaik = 180;
int sudutLenganTurun = 10;
int sudutCapitBuka = 0;
int sudutCapitTutup = 100;
int sudutAwalLengan = 90;
int sudutAwalCapit = 50;
Preferences pref;
bool modeKalibrasi = false;

float posLengan = 0;
float posCapit = 0;
int tujuanLengan = 0;
int tujuanCapit = 0;
bool lenganGerak = false;
bool capitGerak = false;
unsigned long waktuServoTerakhir = 0;
unsigned long waktuLangkahServo = 0;
// Persen terakhir dari dashboard (dilaporkan apa adanya, supaya angka di dashboard
// tidak bergeser karena pembulatan derajat). -1 = belum ada perintah.
int persenLengan = -1, persenCapit = -1;

// ===== SAKLAR CARA GERAK SERVO =====
//   true  = GERAK HALUS: robot menggeser servo pelan-pelan menuju posisi slider
//           (tetap mulus walau internet tersendat)
//   false = LANGSUNG  : servo langsung loncat ke posisi slider (cara lama)
const bool servoHalus = true;

// Pengaturan gerak halus (hanya dipakai kalau servoHalus = true)
const int jedaLangkahServo = 20;     // ms antar langkah (= 1 periode sinyal servo 50 Hz;
                                     //  lebih cepat dari ini justru membuat servo bergetar)
const float langkahMaksLengan = 36;  // mikrodetik per langkah (besar = lebih cepat)
const float langkahMaksCapit  = 28;
const float faktorHalus = 0.18;      // 0.1 = sangat halus/lambat, 0.3 = lebih cepat

// ==================== SD & LOG ====================
bool sdOk = false;
String fileLog = "";
String fileSuhu = "";
const int jumlahLog = 20;
String daftarLog[jumlahLog];
int posLog = 0;
int isiLog = 0;
const unsigned long jedaCatat = 5000;
unsigned long waktuCatat = 0;

// ==================== STATUS BERSAMA (2 inti CPU) ====================
volatile float suhuTerakhir = NAN;
unsigned long waktuBacaSuhu = 0;
volatile bool hotspotTerdeteksi = false;
volatile bool cpTerkirim = false;
volatile bool kirimSegera = false;
volatile bool logKeSDNanti = false;     // tugas Firebase minta loop mencatat "checkpoint terkirim"

// Status Firebase:  1 = tidak ada WiFi  2 = terkirim  3 = gagal  4 = menunggu
volatile int fbStatus = 4;
volatile int fbKodeHttp = 0;
volatile unsigned long fbWaktuOk = 0;
volatile bool dengarAktif = false;       // sedang tersambung ke aliran perintah Firebase

// Status JSON disiapkan di loop (inti 1), dikirim oleh tugas Firebase (inti 0)
SemaphoreHandle_t kunciStatus;
String statusSiap = "";
unsigned long waktuSusunStatus = 0;

// Antrian perintah dari Firebase (inti 0) ke loop (inti 1)
struct Perintah { char kunci[8]; char nilai[48]; bool awal; };
QueueHandle_t antrianPerintah;

// Nomor perintah sekali-jalan yang sudah dikerjakan (supaya tidak dobel)
int64_t nomorJam = 0, nomorKalSimpan = 0, nomorKalReset = 0, nomorSdUlang = 0, nomorKalMode = 0;
int64_t nomorGantiWifi = 0;

String getFormattedTime() {
  DateTime now = rtc.now();
  char buffer[25];
  sprintf(buffer, "%02d/%02d/%04d %02d:%02d:%02d",
          now.day(), now.month(), now.year(), now.hour(), now.minute(), now.second());
  return String(buffer);
}

// ==================== SETUP ====================
void setup() {
  Serial.begin(9600);
  kunciStatus = xSemaphoreCreateMutex();
  antrianPerintah = xQueueCreate(40, sizeof(Perintah));

  // Batas servo hasil kalibrasi
  pref.begin("servo", false);
  sudutLenganNaik  = pref.getInt("lnaik",  sudutLenganNaik);
  sudutLenganTurun = pref.getInt("lturun", sudutLenganTurun);
  sudutCapitBuka   = pref.getInt("cbuka",  sudutCapitBuka);
  sudutCapitTutup  = pref.getInt("ctutup", sudutCapitTutup);
  sudutAwalLengan  = pref.getInt("lawal",  sudutAwalLengan);
  sudutAwalCapit   = pref.getInt("cawal",  sudutAwalCapit);
  sudutAwalLengan = constrain(sudutAwalLengan, min(sudutLenganTurun, sudutLenganNaik), max(sudutLenganTurun, sudutLenganNaik));
  sudutAwalCapit  = constrain(sudutAwalCapit,  min(sudutCapitBuka, sudutCapitTutup),   max(sudutCapitBuka, sudutCapitTutup));

  // Servo (HARUS sebelum motor; timer 0 & 1 khusus servo)
  ESP32PWM::allocateTimer(0);
  ESP32PWM::allocateTimer(1);
  servoLengan.setPeriodHertz(50);
  servoCapit.setPeriodHertz(50);
  servoLengan.attach(pinServoLengan, 500, 2400);
  servoCapit.attach(pinServoCapit, 500, 2400);
  posLengan = tujuanLengan = derajatKeUs(sudutAwalLengan);
  posCapit = tujuanCapit = derajatKeUs(sudutAwalCapit);
  servoLengan.writeMicroseconds((int)posLengan);
  servoCapit.writeMicroseconds((int)posCapit);

  // Motor
  pinMode(ENA, OUTPUT); pinMode(in1, OUTPUT); pinMode(in2, OUTPUT);
  pinMode(in3, OUTPUT); pinMode(in4, OUTPUT); pinMode(ENB, OUTPUT);
  stopMotor();

  // RTC (21/22), MLX (16/17), SD (CS 15)
  Wire.begin();
  if (!rtc.begin()) Serial.println("Gagal Inisialisasi RTC!");
  else { if (rtc.lostPower()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__))); Serial.println("RTC Berhasil."); }
  I2C_MLX.begin(16, 17, 100000);
  if (!mlx.begin(0x5A, &I2C_MLX)) Serial.println("Gagal Inisialisasi Sensor Suhu MLX90614!");
  else Serial.println("Sensor Suhu MLX90614 Berhasil.");
  suhuTerakhir = mlx.readObjectTempC();
  sdOk = SD.begin(CS_PIN);
  if (!sdOk) Serial.println("Gagal Inisialisasi SD Card!");
  else { Serial.println("SD Card Berhasil."); pilihNamaFile(); }
  logKeSD("Sistem Dinyalakan (Boot)");

  // ===== WiFi lewat WiFi Manager =====
  WiFi.mode(WIFI_STA);
  WiFiManager wm;
  pinMode(pinTombolWiFi, INPUT_PULLUP);
  Serial.println("Tahan tombol BOOT sekarang (3 detik) untuk ganti WiFi...");
  bool paksaPortal = false;
  for (int i = 0; i < 30; i++) {          // 3 detik
    if (digitalRead(pinTombolWiFi) == LOW) { paksaPortal = true; break; }
    delay(100);
  }
  wm.setConnectTimeout(20);               // coba WiFi tersimpan 20 detik
  wm.setConfigPortalTimeout(300);         // portal terbuka maks 5 menit
  bool ok;
  if (paksaPortal) {
    Serial.println("Portal WiFi dibuka: sambungkan HP ke AAACLAN-SETUP");
    ok = wm.startConfigPortal(namaPortal, sandiPortal);
  } else {
    Serial.println("Menyambung ke WiFi tersimpan... (kalau gagal, portal AAACLAN-SETUP dibuka)");
    ok = wm.autoConnect(namaPortal, sandiPortal);
  }
  if (!ok) {
    Serial.println("WiFi belum diatur. Restart...");
    delay(1000);
    ESP.restart();
  }
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  Serial.print("WiFi tersambung: ");
  Serial.print(WiFi.SSID());
  Serial.print("  IP ");
  Serial.println(WiFi.localIP());
  logKeSD("WIFI OK " + WiFi.SSID());

  // Tugas Firebase di inti 0 (loop robot di inti 1)
  xTaskCreatePinnedToCore(tugasDengarPerintah, "fbDengar", 10240, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(tugasKirimStatus,    "fbKirim",  10240, NULL, 1, NULL, 0);

  Serial.println("Kalibrasi servo lewat Serial: ketik C45 (capit) atau L90 (lengan)");
}

// ==================== LOOP ====================
void loop() {
  // 1. Jalankan perintah dari Firebase
  Perintah p;
  while (xQueueReceive(antrianPerintah, &p, 0) == pdTRUE) terapkanPerintah(p);

  // 2. Baca suhu tiap 1 detik + checkpoint
  if (millis() - waktuBacaSuhu >= 1000) {
    waktuBacaSuhu = millis();
    suhuTerakhir = mlx.readObjectTempC();
    if (!hotspotTerdeteksi && !isnan(suhuTerakhir) && suhuTerakhir >= suhuCheckpoint) {
      hotspotTerdeteksi = true;
      kirimSegera = true;
      Serial.printf("CHECKPOINT: hotspot terdeteksi! Suhu %.1f C\n", (float)suhuTerakhir);
      logKeSD("CHECKPOINT HOTSPOT TERDETEKSI " + String(suhuTerakhir, 1) + "C");
    }
  }

  if (logKeSDNanti) { logKeSDNanti = false; logKeSD("CHECKPOINT TERKIRIM KE FIREBASE PANITIA"); }

  // 3. Siapkan status untuk dashboard (dikirim tugas Firebase)
  if (millis() - waktuSusunStatus >= jedaStatus || kirimSegera) {
    waktuSusunStatus = millis();
    String s = susunStatus();
    xSemaphoreTake(kunciStatus, portMAX_DELAY);
    statusSiap = s;
    xSemaphoreGive(kunciStatus);
  }

  // 4. Kalibrasi lewat Serial Monitor
  if (Serial.available()) {
    String teks = Serial.readStringUntil('\n');
    teks.trim(); teks.toUpperCase();
    if (teks.length() >= 2 && (teks[0] == 'C' || teks[0] == 'L')) {
      int sudut = constrain(teks.substring(1).toInt(), 0, 180);
      if (teks[0] == 'C') { posCapit = tujuanCapit = derajatKeUs(sudut); servoCapit.writeMicroseconds((int)posCapit); Serial.printf("Capit ke %d derajat\n", sudut); }
      else                { posLengan = tujuanLengan = derajatKeUs(sudut); servoLengan.writeMicroseconds((int)posLengan); Serial.printf("Lengan ke %d derajat\n", sudut); }
    } else if (teks.length() > 0) {
      Serial.println("Format: C45 (capit) atau L90 (lengan), sudut 0-180");
    }
  }

  // 5. Catat suhu ke SD (ditunda saat servo digeser)
  if (millis() - waktuCatat >= jedaCatat && !servoBergerak()) {
    waktuCatat = millis();
    catatSuhu();
  }

  // 6. Pengaman motor: tidak ada perintah baru -> berhenti
  if (motorJalan && millis() - waktuPerintahMotor > batasDiam) {
    stopMotor();
    motorJalan = false;
    perintahMotor = 'S';
    logKeSD("STOP OTOMATIS (perintah terlambat/putus)");
  }

  // 7. Servo menuju posisi tujuan
  if (servoHalus) {
    // GERAK HALUS: geser sedikit demi sedikit tiap 10 ms
    lenganGerak = capitGerak = false;
    if (millis() - waktuLangkahServo >= jedaLangkahServo) {
      waktuLangkahServo = millis();
      geserHalus(servoLengan, posLengan, tujuanLengan, langkahMaksLengan,
                 modeKalibrasi ? 500 : derajatKeUs(sudutLenganTurun),
                 modeKalibrasi ? 2400 : derajatKeUs(sudutLenganNaik));
      geserHalus(servoCapit, posCapit, tujuanCapit, langkahMaksCapit,
                 modeKalibrasi ? 500 : derajatKeUs(sudutCapitBuka),
                 modeKalibrasi ? 2400 : derajatKeUs(sudutCapitTutup));
    }
    return;
  }
  // LANGSUNG (cara lama)
  if (lenganGerak) {
    lenganGerak = false;
    posLengan = tulisServo(servoLengan, tujuanLengan,
                           modeKalibrasi ? 500 : derajatKeUs(sudutLenganTurun),
                           modeKalibrasi ? 2400 : derajatKeUs(sudutLenganNaik));
  }
  if (capitGerak) {
    capitGerak = false;
    posCapit = tulisServo(servoCapit, tujuanCapit,
                          modeKalibrasi ? 500 : derajatKeUs(sudutCapitBuka),
                          modeKalibrasi ? 2400 : derajatKeUs(sudutCapitTutup));
  }
}

// ==================== JALANKAN PERINTAH ====================
// Isi node "kontrol" di Firebase (ditulis dashboard):
//   m  = "F,<nomor>" / "B,.." / "L,.." / "R,.." / "S,.."   gerak
//   g  = 1 / 2 / 3                                         gear
//   l  = 0-100   (lengan, persen)     c = 0-100 (capit, persen)
//   j  = "th,bl,tg,jam,mnt,dtk,<nomor>"                    sinkron jam
//   km = "1,<nomor>" / "0,<nomor>"                          mode kalibrasi
//   kl / kc = sudut 0-180                                   gerak saat kalibrasi
//   ks = "jenis,sudut,<nomor>"                              simpan kalibrasi
//   kr = <nomor>                                            reset kalibrasi
//   sd = <nomor>                                            sambung ulang SD
//   wr = <nomor>                                            ganti WiFi (hapus WiFi tersimpan + restart)
// "awal" = data lama yang terbaca saat baru tersambung: perintah gerak &
// perintah sekali-jalan diabaikan supaya robot tidak bergerak sendiri.
int64_t ambilNomor(const char* s) {
  const char* koma = strrchr(s, ',');
  return strtoll(koma ? koma + 1 : s, NULL, 10);
}

void terapkanPerintah(const Perintah &p) {
  String k = p.kunci;
  const char* v = p.nilai;

  if (k == "m") {
    if (p.awal) return;
    int64_t n = ambilNomor(v);
    if (n <= nomorGerakTerakhir) return;           // perintah lama / datang terlambat
    nomorGerakTerakhir = n;
    char c = v[0];
    if (c == 'S') {
      if (motorJalan) logKeSD("STOP");
      stopMotor(); motorJalan = false; perintahMotor = 'S';
    } else if (c == 'F' || c == 'B' || c == 'L' || c == 'R') {
      waktuPerintahMotor = millis();
      if (!motorJalan || c != perintahMotor) {
        perintahMotor = c;                         // dipakai aturKecepatan()
        if (c == 'F') { maju(); logKeSD("MAJU"); }
        else if (c == 'B') { mundur(); logKeSD("MUNDUR"); }
        else if (c == 'L') { kiri(); logKeSD("BELOK KIRI"); }
        else { kanan(); logKeSD("BELOK KANAN"); }
      }
      perintahMotor = c;
      motorJalan = true;
    }
  }
  else if (k == "g") {
    int g = atoi(v);
    if (g == 1) kecepatan = kecepatanPelan;
    else if (g == 3) kecepatan = kecepatanCepat;
    else kecepatan = kecepatanSedang;
    if (motorJalan) aturKecepatan();
    if (!p.awal) logKeSD("KECEPATAN " + String(kecepatan));
  }
  else if (k == "l" || k == "c") {
    if (p.awal) return;                            // posisi lama tidak dipakai saat nyala
    int persen = constrain(atoi(v), 0, 100);
    if (k == "l") {
      persenLengan = persen;
      int sudut = sudutLenganTurun + (sudutLenganNaik - sudutLenganTurun) * persen / 100;
      tujuanLengan = derajatKeUs(sudut); lenganGerak = true;
    } else {
      persenCapit = persen;
      int sudut = sudutCapitBuka + (sudutCapitTutup - sudutCapitBuka) * persen / 100;
      tujuanCapit = derajatKeUs(sudut); capitGerak = true;
    }
  }
  else if (k == "j") {
    if (p.awal) return;
    int64_t n = ambilNomor(v); if (n <= nomorJam) return; nomorJam = n;
    int y, mo, d, h, mi, s;
    if (sscanf(v, "%d,%d,%d,%d,%d,%d", &y, &mo, &d, &h, &mi, &s) == 6) {
      rtc.adjust(DateTime(y, mo, d, h, mi, s));
      Serial.println("Waktu RTC disinkronkan dari dashboard");
    }
  }
  else if (k == "km") {
    if (p.awal) return;
    int64_t n = ambilNomor(v); if (n <= nomorKalMode) return; nomorKalMode = n;
    modeKalibrasi = (v[0] == '1');
    if (!modeKalibrasi) {
      tujuanLengan = constrain(tujuanLengan, derajatKeUs(min(sudutLenganTurun, sudutLenganNaik)), derajatKeUs(max(sudutLenganTurun, sudutLenganNaik)));
      tujuanCapit  = constrain(tujuanCapit,  derajatKeUs(min(sudutCapitBuka, sudutCapitTutup)),   derajatKeUs(max(sudutCapitBuka, sudutCapitTutup)));
      lenganGerak = capitGerak = true;
    }
    logKeSD(modeKalibrasi ? "MODE KALIBRASI MASUK" : "MODE KALIBRASI KELUAR");
  }
  else if (k == "kl" || k == "kc") {
    if (p.awal || !modeKalibrasi) return;
    int sudut = constrain(atoi(v), 0, 180);
    if (k == "kl") { persenLengan = -1; tujuanLengan = derajatKeUs(sudut); lenganGerak = true; }
    else           { persenCapit = -1; tujuanCapit  = derajatKeUs(sudut); capitGerak = true; }
  }
  else if (k == "ks") {
    if (p.awal) return;
    int64_t n = ambilNomor(v); if (n <= nomorKalSimpan) return; nomorKalSimpan = n;
    char jenis[8] = ""; int sd = 0;
    if (sscanf(v, "%7[^,],%d", jenis, &sd) != 2) return;
    sd = constrain(sd, 0, 180);
    String j = jenis;
    if (j == "naik")       { sudutLenganNaik = sd;  pref.putInt("lnaik", sd); }
    else if (j == "turun") { sudutLenganTurun = sd; pref.putInt("lturun", sd); }
    else if (j == "buka")  { sudutCapitBuka = sd;   pref.putInt("cbuka", sd); }
    else if (j == "tutup") { sudutCapitTutup = sd;  pref.putInt("ctutup", sd); }
    else if (j == "lawal") { sudutAwalLengan = sd;  pref.putInt("lawal", sd); }
    else if (j == "cawal") { sudutAwalCapit = sd;   pref.putInt("cawal", sd); }
    else return;
    logKeSD("KALIBRASI " + j + " = " + String(sd));
  }
  else if (k == "kr") {
    if (p.awal) return;
    int64_t n = ambilNomor(v); if (n <= nomorKalReset) return; nomorKalReset = n;
    pref.clear();
    sudutLenganNaik = 180; sudutLenganTurun = 10;
    sudutCapitBuka = 0;    sudutCapitTutup = 100;
    sudutAwalLengan = 90;  sudutAwalCapit = 50;
    logKeSD("KALIBRASI DIRESET");
  }
  else if (k == "wr") {
    if (p.awal) return;                            // perintah lama: abaikan
    int64_t n = ambilNomor(v); if (n <= nomorGantiWifi) return; nomorGantiWifi = n;
    stopMotor(); motorJalan = false;
    logKeSD("GANTI WIFI DARI DASHBOARD: WiFi tersimpan dihapus, restart");
    Serial.println("Ganti WiFi dari dashboard: hapus WiFi tersimpan, restart -> AAACLAN-SETUP");
    delay(500);
    WiFiManager wm;
    wm.resetSettings();
    delay(200);
    ESP.restart();
  }
  else if (k == "sd") {
    if (p.awal) return;
    int64_t n = ambilNomor(v); if (n <= nomorSdUlang) return; nomorSdUlang = n;
    SD.end();
    sdOk = SD.begin(CS_PIN);
    if (sdOk && fileLog == "") pilihNamaFile();
    logKeSD(sdOk ? "SD CARD TERSAMBUNG" : "SD CARD GAGAL");
  }
}

// ==================== SUSUN STATUS (dibaca dashboard) ====================
String teksAman(const String &s) {          // supaya aman di dalam JSON
  String o; o.reserve(s.length() + 8);
  for (unsigned int i = 0; i < s.length(); i++) {
    char ch = s[i];
    if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
    else if (ch >= 32) o += ch;
  }
  return o;
}

String susunStatus() {
  float suhu = suhuTerakhir;
  String log = "";
  for (int k = 0; k < isiLog && k < 10; k++) {
    int idx = (posLog - 1 - k + jumlahLog) % jumlahLog;
    log += teksAman(daftarLog[idx]) + "\\n";
  }
  long fbDetik = fbWaktuOk ? (long)((millis() - fbWaktuOk) / 1000) : -1;
  String j = "{";
  j += "\"suhu\":\"" + (isnan(suhu) ? String("nan") : String(suhu, 1)) + "\"";
  j += ",\"waktu\":\"" + getFormattedTime() + "\"";
  j += ",\"sd\":\"" + String(sdOk ? "OK" : "GAGAL") + "\"";
  j += ",\"file\":\"" + nomorFile() + "\"";
  j += ",\"fb\":" + String((int)fbStatus) + ",\"fbkode\":" + String((int)fbKodeHttp) + ",\"fbdetik\":" + String(fbDetik);
  j += ",\"lengan\":" + String(persenLengan >= 0 ? persenLengan : persenServo(tujuanLengan, sudutLenganTurun, sudutLenganNaik));
  j += ",\"capit\":"  + String(persenCapit  >= 0 ? persenCapit  : persenServo(tujuanCapit,  sudutCapitBuka,  sudutCapitTutup));
  j += ",\"gerak\":\"" + String(perintahMotor) + "\"";
  j += ",\"hot\":" + String(hotspotTerdeteksi ? 1 : 0);
  j += ",\"cp\":" + String(cpTerkirim ? 1 : 0);
  j += ",\"up\":" + String(millis() / 1000);
  j += ",\"wifi\":\"" + teksAman(WiFi.SSID()) + "\",\"rssi\":" + String(WiFi.RSSI());
  j += ",\"kal\":{\"lnaik\":" + String(sudutLenganNaik) + ",\"lturun\":" + String(sudutLenganTurun) +
       ",\"cbuka\":" + String(sudutCapitBuka) + ",\"ctutup\":" + String(sudutCapitTutup) +
       ",\"lawal\":" + String(sudutAwalLengan) + ",\"cawal\":" + String(sudutAwalCapit) +
       ",\"lengan\":" + String(usKeDerajat(tujuanLengan)) + ",\"capit\":" + String(usKeDerajat(tujuanCapit)) + "}";
  j += ",\"log\":\"" + log + "\"";
  j += "}";
  return j;
}

// Geser servo sedikit menuju tujuan: cepat saat jauh, melambat saat dekat.
// Tidak menulis apa pun kalau sudah sampai.
void geserHalus(Servo &sv, float &pos, int tujuan, float langkahMaks, int batasA, int batasB) {
  int t = constrain(tujuan, min(batasA, batasB), max(batasA, batasB));
  float sisa = t - pos;
  if (fabs(sisa) < 1.0) {
    if ((int)pos != t) { pos = t; sv.writeMicroseconds(t); }
    return;
  }
  float langkah = sisa * faktorHalus;
  if (fabs(langkah) < 2) langkah = (sisa > 0) ? 2 : -2;     // jangan terlalu pelan di ujung
  langkah = constrain(langkah, -langkahMaks, langkahMaks);
  if (fabs(langkah) > fabs(sisa)) langkah = sisa;
  pos += langkah;
  sv.writeMicroseconds((int)pos);
  waktuServoTerakhir = millis();                             // untuk menunda tulis SD
}

// ==================== SERVO: BANTUAN ====================
int tulisServo(Servo &sv, int tujuanUs, int batasA, int batasB) {
  int us = constrain(tujuanUs, min(batasA, batasB), max(batasA, batasB));
  sv.writeMicroseconds(us);
  waktuServoTerakhir = millis();
  return us;
}

// Servo dianggap sedang digerakkan sampai 300 ms setelah perintah terakhir
bool servoBergerak() {
  return millis() - waktuServoTerakhir < 300;
}

// Gerak halus: mulai pelan -> makin cepat -> melambat sebelum berhenti
//   aktif  = tombol sedang ditahan
//   batasA, batasB = batas gerak (servo tidak akan melewati ini)

int persenServo(int posUs, int sudut0, int sudut100) {
  int a = derajatKeUs(sudut0), b = derajatKeUs(sudut100);
  if (a == b) return 0;
  return constrain((long)(posUs - a) * 100 / (b - a), 0, 100);
}

// Ubah derajat (0-180) ke mikrodetik (500-2400) supaya gerak lebih halus
int usKeDerajat(int us) {
  return constrain(map(us, 500, 2400, 0, 180), 0, 180);
}

int derajatKeUs(int derajat) {
  return map(derajat, 0, 180, 500, 2400);
}

// ==================== NAMA FILE BARU TIAP NYALA ====================
// Cari nomor yang belum dipakai: log_001.txt, log_002.txt, ...
void pilihNamaFile() {
  for (int n = 1; n <= 999; n++) {
    char namaL[20], namaS[20];
    sprintf(namaL, "/log_%03d.txt", n);
    sprintf(namaS, "/suhu_%03d.csv", n);
    if (!SD.exists(namaL) && !SD.exists(namaS)) {
      fileLog = namaL;
      fileSuhu = namaS;
      Serial.print("File baru: ");
      Serial.print(fileLog);
      Serial.print(" dan ");
      Serial.println(fileSuhu);
      return;
    }
  }
  // Kalau sudah 999 file, pakai nomor terakhir
  fileLog = "/log_999.txt";
  fileSuhu = "/suhu_999.csv";
}

// Ambil nomor file yang sedang dipakai, misal "/log_003.txt" -> "003"
String nomorFile() {
  if (fileLog.length() < 8) return "-";
  return fileLog.substring(5, 8);
}

// ==================== FUNGSI LOGGING SD CARD ====================
void logKeSD(String aksi) {
  String waktu = getFormattedTime();
  String dataLog = waktu + " | Suhu: " + String(suhuTerakhir, 1) + "C | CMD: " + aksi;

  // Simpan ke daftar log di memori (tampil di dashboard walau SD gagal)
  daftarLog[posLog] = dataLog;
  posLog = (posLog + 1) % jumlahLog;
  if (isiLog < jumlahLog) isiLog++;

  // Simpan ke SD card kalau tersedia
  if (!sdOk) return;
  File file = SD.open(fileLog, FILE_APPEND);
  if (file) {
    file.println(dataLog);
    file.close();
  } else {
    sdOk = false;   // kartu dicabut / rusak
  }
}

// ==================== FIREBASE: KIRIM DATA (inti 0) ====================
// Tiap 1 detik : status robot  -> Firebase TIM     (/status)
// Saat suhu >= 45 C : {"hotspot":true,"suhu":..} -> Firebase PANITIA (sampai berhasil)
bool kirimPatch(HTTPClient &http, WiFiClientSecure &client, const String &url,
                const String &data, int &kode) {
  http.setTimeout(4000);
  if (!http.begin(client, url)) { kode = -1; return false; }
  http.addHeader("Content-Type", "application/json");
  kode = http.PATCH(data);
  bool ok = (kode >= 200 && kode < 300);
  if (kode > 0) http.getString();              // ada balasan (OK / ditolak): sambungan dipakai lagi
  else http.end();                             // sambungan rusak -> buat baru
  return ok;
}

// Kirim data dalam SATU tugas, bergantian, supaya hanya ada 1 sambungan HTTPS
// kirim pada satu waktu (memori ESP32 hanya cukup untuk 2 sambungan HTTPS:
// 1 untuk dengar perintah + 1 untuk kirim).
//   - tiap 1 detik : status robot -> Firebase TIM (sambungan dipakai ulang)
//   - saat suhu >= 45 C : {"hotspot":true,"suhu":..} -> Firebase PANITIA
//     (sambungan TIM ditutup dulu, kirim ke panitia, lalu ditutup lagi)
bool kirimSekali(const String &url, const String &data, int &kode) {
  WiFiClientSecure c;
  c.setInsecure();
  HTTPClient h;
  bool ok = kirimPatch(h, c, url, data, kode);
  h.end();
  c.stop();
  return ok;
}

void tugasKirimStatus(void *param) {
  String urlStatus = String("https://") + fbHost + fbTim + "/status.json";
  WiFiClientSecure *clientTim = nullptr;
  HTTPClient *httpTim = nullptr;
  unsigned long waktuPanitia = 0;
  bool gagalStatusDicetak = false;
  int kodeLama = 0;

  for (;;) {
    for (unsigned long t = 0; t < jedaStatus && !kirimSegera; t += 50) vTaskDelay(50 / portTICK_PERIOD_MS);
    if (WiFi.status() != WL_CONNECTED) { fbStatus = 1; vTaskDelay(500 / portTICK_PERIOD_MS); continue; }
    bool segera = kirimSegera;
    kirimSegera = false;

    // ---- 1. Checkpoint ke Firebase PANITIA (hanya saat suhu >= 45 C) ----
    if (hotspotTerdeteksi && !cpTerkirim &&
        (segera || waktuPanitia == 0 || millis() - waktuPanitia >= jedaUlangPanitia)) {
      waktuPanitia = millis();
      // tutup sambungan TIM dulu supaya memori cukup
      if (httpTim) { httpTim->end(); delete httpTim; httpTim = nullptr; }
      if (clientTim) { clientTim->stop(); delete clientTim; clientTim = nullptr; }

      float suhu = suhuTerakhir;
      String data = "{\"hotspot\":true";
      if (!isnan(suhu)) data += ",\"suhu\":" + String(suhu, 1);
      data += "}";
      int kode = 0;
      if (kirimSekali(panitiaURL, data, kode)) {
        fbStatus = 2;
        fbWaktuOk = millis();
        cpTerkirim = true;
        Serial.printf("CHECKPOINT: %s BERHASIL masuk Firebase panitia\n", data.c_str());
        logKeSDNanti = true;
      } else {
        fbStatus = 3;
        if (kode != kodeLama)
          Serial.printf("Firebase PANITIA menolak/gagal (kode %d) data %s | memori bebas %u, blok terbesar %u\n",
                        kode, data.c_str(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
      }
      kodeLama = kode;
      fbKodeHttp = kode;
    }

    // ---- 2. Status robot ke Firebase TIM ----
    xSemaphoreTake(kunciStatus, portMAX_DELAY);
    String status = statusSiap;
    xSemaphoreGive(kunciStatus);
    if (status.length() == 0) continue;
    if (!clientTim) { clientTim = new WiFiClientSecure(); clientTim->setInsecure(); }
    if (!httpTim)   { httpTim = new HTTPClient(); httpTim->setReuse(true); }
    int kode = 0;
    if (kirimPatch(*httpTim, *clientTim, urlStatus, status, kode)) {
      gagalStatusDicetak = false;
    } else if (!gagalStatusDicetak) {
      Serial.printf("Firebase TIM (status) GAGAL: %d | memori bebas %u, blok terbesar %u\n",
                    kode, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
      gagalStatusDicetak = true;
    }
  }
}

// ==================== FIREBASE: DENGAR PERINTAH (inti 0) ====================
// Memakai "streaming" Firebase (Server-Sent Events): Firebase langsung
// mendorong perubahan node kontrol ke ESP32, jadi tidak perlu bertanya terus.

// Baca 1 byte, otomatis membuka bungkus "chunked" kalau dipakai server
WiFiClientSecure *sseClient = nullptr;
bool sseChunked = false;
long sseSisaChunk = 0;

int bacaByte() {
  if (sseChunked && sseSisaChunk == 0) {
    String ukuran = sseClient->readStringUntil('\n');
    ukuran.trim();
    if (ukuran.length() == 0) { ukuran = sseClient->readStringUntil('\n'); ukuran.trim(); }
    sseSisaChunk = strtol(ukuran.c_str(), NULL, 16);
    if (sseSisaChunk <= 0) return -2;            // akhir aliran
  }
  int c = sseClient->read();
  if (c >= 0 && sseChunked) sseSisaChunk--;
  return c;
}

void kirimKeAntrian(const String &kunci, const String &nilai, bool awal) {
  if (kunci.length() == 0 || kunci.length() > 7) return;
  Perintah p;
  memset(&p, 0, sizeof(p));
  strncpy(p.kunci, kunci.c_str(), sizeof(p.kunci) - 1);
  strncpy(p.nilai, nilai.c_str(), sizeof(p.nilai) - 1);
  p.awal = awal;
  xQueueSend(antrianPerintah, &p, 0);
}

String buangKutip(String v) {
  v.trim();
  if (v.length() >= 2 && v[0] == '"' && v[v.length() - 1] == '"') v = v.substring(1, v.length() - 1);
  return v;
}

// Pecah objek datar {"m":"F,1","g":2,...} lalu masukkan ke antrian
void pecahObjek(const String &obj, bool awal) {
  int i = obj.indexOf('{');
  if (i < 0) return;
  i++;
  while (i < (int)obj.length()) {
    int k1 = obj.indexOf('"', i);          if (k1 < 0) break;
    int k2 = obj.indexOf('"', k1 + 1);     if (k2 < 0) break;
    String kunci = obj.substring(k1 + 1, k2);
    int titik2 = obj.indexOf(':', k2);     if (titik2 < 0) break;
    int a = titik2 + 1;
    while (a < (int)obj.length() && obj[a] == ' ') a++;
    int b;
    if (obj[a] == '"') { b = obj.indexOf('"', a + 1); if (b < 0) break; b++; }
    else { b = a; while (b < (int)obj.length() && obj[b] != ',' && obj[b] != '}') b++; }
    kirimKeAntrian(kunci, buangKutip(obj.substring(a, b)), awal);
    i = b + 1;
  }
}

// data dari Firebase: {"path":"/","data":{...}}  atau  {"path":"/m","data":"F,123"}
void prosesData(const String &d, bool awal) {
  int p1 = d.indexOf("\"path\":\"");
  if (p1 < 0) return;
  int p2 = d.indexOf('"', p1 + 8);
  String path = d.substring(p1 + 8, p2);
  int q = d.indexOf("\"data\":", p2);
  if (q < 0) return;
  String isi = d.substring(q + 7, d.lastIndexOf('}'));
  isi.trim();
  if (path == "/") {
    if (isi.startsWith("{")) pecahObjek(isi, awal);
  } else {
    String kunci = path.substring(1);
    if (kunci.indexOf('/') >= 0) return;
    if (isi == "null") return;
    kirimKeAntrian(kunci, buangKutip(isi), awal);
  }
}

void tugasDengarPerintah(void *param) {
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) { dengarAktif = false; vTaskDelay(500 / portTICK_PERIOD_MS); continue; }

    WiFiClientSecure client;
    client.setInsecure();
    sseClient = &client;
    String host = fbHost;
    String path = String(fbTim) + "/kontrol.json";
    bool lanjut = false;

    for (int pindah = 0; pindah < 3; pindah++) {
      if (!client.connect(host.c_str(), 443)) { Serial.println("Firebase dengar: gagal sambung"); break; }
      client.print(String("GET ") + path + " HTTP/1.1\r\nHost: " + host +
                   "\r\nAccept: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n");
      // tunggu balasan Firebase (maks 8 detik)
      unsigned long tunggu = millis();
      while (client.connected() && !client.available() && millis() - tunggu < 8000) vTaskDelay(10 / portTICK_PERIOD_MS);
      String baris = client.readStringUntil('\n');     // contoh: "HTTP/1.1 200 OK"
      int sp = baris.indexOf(' ');
      int kode = sp > 0 ? baris.substring(sp + 1, sp + 4).toInt() : 0;
      String lokasi = "";
      sseChunked = false; sseSisaChunk = 0;
      while (client.connected()) {
        String h = client.readStringUntil('\n'); h.trim();
        if (h.length() == 0) break;
        String hk = h; hk.toLowerCase();
        if (hk.startsWith("location:")) { lokasi = h.substring(9); lokasi.trim(); }
        if (hk.startsWith("transfer-encoding:") && hk.indexOf("chunked") > 0) sseChunked = true;
      }
      if (kode == 307 && lokasi.startsWith("https://")) {     // Firebase minta pindah server
        client.stop();
        String sisa = lokasi.substring(8);
        int garis = sisa.indexOf('/');
        host = sisa.substring(0, garis);
        path = sisa.substring(garis);
        continue;
      }
      if (kode != 200) { Serial.printf("Firebase dengar: ditolak (%d)\n", kode); break; }
      lanjut = true;
      break;
    }

    if (lanjut) {
      dengarAktif = true;
      Serial.println("Firebase: siap menerima perintah dari dashboard");
      bool awal = true;
      String acara = "", baris = "";
      unsigned long terakhir = millis();
      while (client.connected()) {
        if (!client.available()) {
          if (millis() - terakhir > 45000) break;     // Firebase kirim keep-alive tiap ~30 dtk
          vTaskDelay(5 / portTICK_PERIOD_MS);
          continue;
        }
        int c = bacaByte();
        if (c == -2) break;
        if (c < 0) continue;
        terakhir = millis();
        if (c == '\r') continue;
        if (c != '\n') { if (baris.length() < 1500) baris += (char)c; continue; }
        // satu baris lengkap
        if (baris.startsWith("event:")) { acara = baris.substring(6); acara.trim(); }
        else if (baris.startsWith("data:")) {
          String d = baris.substring(5); d.trim();
          if (acara == "put" || acara == "patch") { prosesData(d, awal); if (acara == "put") awal = false; }
          else if (acara == "cancel" || acara == "auth_revoked") { baris = ""; break; }
        }
        baris = "";
      }
    }
    dengarAktif = false;
    client.stop();
    sseClient = nullptr;
    vTaskDelay(1000 / portTICK_PERIOD_MS);       // coba sambung lagi
  }
}

// ==================== CATAT SUHU KE SD (CSV) ====================
void catatSuhu() {
  if (!sdOk) return;

  DateTime now = rtc.now();
  char baris[40];
  sprintf(baris, "%02d/%02d/%04d,%02d:%02d:%02d,",
          now.day(), now.month(), now.year(),
          now.hour(), now.minute(), now.second());
  String data = String(baris) + String(suhuTerakhir, 1);

  File file = SD.open(fileSuhu, FILE_APPEND);
  if (!file) { sdOk = false; return; }
  if (file.size() == 0) file.println("Tanggal,Jam,Suhu (C)");   // judul kolom
  file.println(data);
  file.close();
}

// ==================== FUNGSI GERAK MOTOR ====================
// ENA = roda kiri, ENB = roda kanan
void aturKecepatan() {
  int kiri = 100, kanan = 100;                       // belok di tempat: tanpa koreksi
  if (perintahMotor == 'F') { kiri = persenKiriMaju;   kanan = persenKananMaju; }
  if (perintahMotor == 'B') { kiri = persenKiriMundur; kanan = persenKananMundur; }
  analogWrite(ENA, kecepatan * kiri / 100);
  analogWrite(ENB, kecepatan * kanan / 100);
}

void maju() {
  aturKecepatan();
  digitalWrite(in1, HIGH); digitalWrite(in2, LOW);
  digitalWrite(in3, HIGH); digitalWrite(in4, LOW);
}
void mundur() {
  aturKecepatan();
  digitalWrite(in1, LOW); digitalWrite(in2, HIGH);
  digitalWrite(in3, LOW); digitalWrite(in4, HIGH);
}
void kiri() {
  aturKecepatan();
  digitalWrite(in1, LOW); digitalWrite(in2, HIGH);
  digitalWrite(in3, HIGH); digitalWrite(in4, LOW);
}
void kanan() {
  aturKecepatan();
  digitalWrite(in1, HIGH); digitalWrite(in2, LOW);
  digitalWrite(in3, LOW); digitalWrite(in4, HIGH);
}
void stopMotor() {
  analogWrite(ENA, 0); analogWrite(ENB, 0);   // PWM benar-benar 0
  digitalWrite(in1, LOW); digitalWrite(in2, LOW);
  digitalWrite(in3, LOW); digitalWrite(in4, LOW);
}