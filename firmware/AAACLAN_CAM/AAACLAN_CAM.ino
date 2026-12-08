/*
  AAACLAN_CAM - ESP32-CAM AI Thinker (OV5640 / OV3660 / OV2640)
  Berdasarkan program HELIX_CAM, disesuaikan dengan sistem AAACLAN.

  Video dikirim LANGSUNG ke HP/laptop lewat WiFi, tanpa server (aturan QC).

  WiFi memakai WiFiManager (hotspot bisa diganti tanpa mengubah kode):
    - Coba hotspot tersimpan 20 detik. Gagal -> WiFi "AAACAM-SETUP" (sandi 8karakter)
      terbuka 2 menit untuk memilih hotspot.
    - Portal tidak diisi -> WiFi CADANGAN "AAACAM" (sandi 8karakter),
      video di http://192.168.4.1
    - Setelah tersambung, alamat kamera berakhiran .201 (contoh 192.168.59.201)
    - Ganti hotspot: menu roda gigi -> "Ganti WiFi", atau buka /wifi-reset?ok=1

  Port 80 : /  (halaman kamera), /status, /control?var=NAMA&val=NILAI,
            /flash?state=on|off, /capture, /ping, /gantiwifi, /wifi-reset?ok=1
  Port 81 : /stream  (video MJPEG)

  Arduino IDE:
    Board            : AI Thinker ESP32-CAM
    PSRAM            : Enabled
    Partition Scheme : Huge APP (3MB No OTA/1MB SPIFFS)
    Library          : WiFiManager (oleh tzapu)
*/

#include "esp_camera.h"
#include <WiFi.h>
#include <WiFiManager.h>
#include <WebServer.h>
#include "esp_http_server.h"
#include "lwip/sockets.h"

// ================ WIFI MANAGER ================
const char *PORTAL_NAME      = "AAACAM-SETUP";   // WiFi pengaturan hotspot
const char *PORTAL_PASSWORD  = "8karakter";
const char *CADANGAN_SSID    = "AAACAM";         // WiFi cadangan kalau portal tidak diisi
const char *CADANGAN_PASSWORD = "8karakter";
const int nomorIPKamera = 201;                   // robot .200, kamera .201
bool modeCadangan = false;
volatile uint32_t jumlahFrame = 0;               // naik terus selama video mengalir (/ping)

static const char PAGE[] = R"rawliteral(
<!DOCTYPE html><html><head>
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32-CAM</title>
<style>
 *{box-sizing:border-box}
 body{margin:0;background:#000;color:#eee;font-family:sans-serif;overflow:hidden}
 /* Tampilan kamera memenuhi layar */
 #view{position:fixed;inset:0;overflow:hidden}
 /* Ukuran & posisi gambar diatur JavaScript (fungsi tata) */
 #cam{position:absolute;left:50%;top:50%;transform-origin:center center}
 /* Tombol buka menu */
 #btnMenu{position:fixed;top:12px;right:12px;z-index:3;width:48px;height:48px;border:none;
  border-radius:50%;background:rgba(0,0,0,.6);color:#fff;font-size:24px}
 /* Menu pengaturan (laci dari kanan) */
 #menu{position:fixed;top:0;right:0;height:100%;width:300px;max-width:85vw;z-index:4;
  background:#1b1b1b;padding:16px;overflow-y:auto;transform:translateX(100%);transition:transform .3s}
 #menu.buka{transform:translateX(0)}
 #tutup{float:right;background:none;border:none;color:#fff;font-size:26px}
 h3{margin:4px 0 16px}
 .row{display:flex;align-items:center;margin:12px 0;gap:8px}
 .row label{width:110px}
 .row input[type=range],.row select{flex:1}
 .row span{width:28px;text-align:right}
 .putar{width:100%;padding:12px;margin:6px 0 14px;border:none;border-radius:8px;
  background:#2d6cdf;color:#fff;font-size:16px}
</style></head><body>

<div id="view"><img id="cam" src=""></div>
<button id="btnMenu">&#9881;</button>

<div id="menu">
 <button id="tutup">&times;</button>
 <h3>Pengaturan</h3>
 <button class="putar" id="btnPutar">Putar 90&deg; (<span id="sudut">0</span>&deg;)</button>
 <button class="putar" id="btnWifi" style="background:#b45309">Ganti WiFi</button>
 <button class="putar" id="btnFull">Layar penuh (sembunyikan bar browser)</button>
 <div class="row"><label>Perbesar</label><input type="range" id="zoom" min="0" max="100" value="30"><span id="zoomVal">30</span></div>
 <div class="row"><label>Resolusi</label>
  <select id="framesize">
   <option value="13">UXGA 1600x1200</option>
   <option value="10">XGA 1024x768</option>
   <option value="9">SVGA 800x600</option>
   <option value="8">VGA 640x480</option>
   <option value="5" selected>QVGA 320x240</option>
  </select></div>
 <div class="row"><label>Kualitas</label><input type="range" id="quality" min="4" max="63" value="20"><span></span></div>
 <div class="row"><label>Brightness</label><input type="range" id="brightness" min="-2" max="2" value="1"><span></span></div>
 <div class="row"><label>Contrast</label><input type="range" id="contrast" min="-2" max="2" value="0"><span></span></div>
 <div class="row"><label>Saturation</label><input type="range" id="saturation" min="-2" max="2" value="-2"><span></span></div>
 <div class="row"><label>Balik atas-bawah</label><input type="checkbox" id="vflip" checked></div>
 <div class="row"><label>Balik kiri-kanan</label><input type="checkbox" id="hmirror"></div>
 <div class="row"><label>Lampu flash</label><input type="checkbox" id="flash"></div>
</div>

<script>
 const cam = document.getElementById('cam');
 // Sambung video; kalau putus, sambung ulang otomatis
 function sambung(){ cam.src = 'http://' + location.hostname + ':81/stream?t=' + Date.now(); }
 cam.onerror = () => setTimeout(sambung, 1000);
 sambung();
 // Tiap 3 detik cek ke kamera: kalau jumlah gambar tidak bertambah
 // (video macet), sambung ulang otomatis
 setInterval(() => {
   fetch('/ping', {cache: 'no-store'})
     .then(r => r.text())
     .then(t => { const n = parseInt(t); if (n === window._n) sambung(); window._n = n; })
     .catch(() => {});
 }, 3000);

 // Buka / tutup menu
 const menu = document.getElementById('menu');
 document.getElementById('btnMenu').onclick = () => menu.classList.add('buka');
 document.getElementById('tutup').onclick   = () => menu.classList.remove('buka');
 document.getElementById('view').onclick    = () => menu.classList.remove('buka');

 // Putar gambar per 90 derajat & mode tampilan (diingat browser)
 //   PAS    = seluruh gambar terlihat (ada bagian hitam)
 //   SEDANG = lebih besar, gambar hanya sedikit terpotong
 //   PENUH  = memenuhi layar (bisa banyak terpotong)
 // Perbesar: 0 = PAS (gambar utuh) ... 100 = PENUH (memenuhi layar)
 let sudut = 0, zoom = 30;
 try {
   sudut = parseInt(localStorage.getItem('sudut')) || 0;
   const z = parseInt(localStorage.getItem('zoom'));
   if (z >= 0 && z <= 100) zoom = z;
 } catch(e) {}
 const zoomEl = document.getElementById('zoom');
 zoomEl.value = zoom;
 function tata(){
   const w = cam.naturalWidth || 320, h = cam.naturalHeight || 240;
   const miring = sudut % 180 !== 0;
   const lebar = miring ? h : w, tinggi = miring ? w : h;   // ukuran setelah diputar
   const sx = innerWidth / lebar, sy = innerHeight / tinggi;
   const kPas = Math.min(sx, sy), kPenuh = Math.max(sx, sy);
   const k = kPas + (kPenuh - kPas) * zoom / 100;
   cam.style.width  = (w * k) + 'px';
   cam.style.height = (h * k) + 'px';
   cam.style.transform = 'translate(-50%,-50%) rotate(' + sudut + 'deg)';
 }
 function terapkanPutar(){
   document.getElementById('sudut').textContent = sudut;
   document.getElementById('zoomVal').textContent = zoom;
   try { localStorage.setItem('sudut', sudut); localStorage.setItem('zoom', zoom); } catch(e) {}
   tata();
 }
 document.getElementById('btnPutar').onclick = () => { sudut = (sudut + 90) % 360; terapkanPutar(); };
 zoomEl.addEventListener('input', () => { zoom = parseInt(zoomEl.value); terapkanPutar(); });
 // Layar penuh: bar alamat browser hilang, gambar jadi lebih besar
 document.getElementById('btnFull').onclick = () => {
   const d = document.documentElement;
   if (!document.fullscreenElement) {
     (d.requestFullscreen ? d.requestFullscreen() : Promise.reject()).then(() => {
       try { screen.orientation.lock('landscape'); } catch(e) {}
     }).catch(() => {});
   } else document.exitFullscreen();
   menu.classList.remove('buka');
 };
 document.getElementById('btnWifi').onclick = () => {
   if (confirm('Hapus WiFi tersimpan dan buka WiFi pengaturan AAACAM-SETUP?')) {
     fetch('/gantiwifi').catch(() => {});
     alert('Kamera restart. Sambungkan HP ke WiFi AAACAM-SETUP untuk memilih hotspot baru.');
   }
 };
 document.addEventListener('fullscreenchange', () => setTimeout(tata, 300));
 cam.addEventListener('load', tata);
 addEventListener('resize', tata);
 setInterval(tata, 1000);   // jaga-jaga kalau resolusi diganti
 terapkanPutar();

 // Kirim pengaturan ke kamera
 function kirim(id, val){ fetch('/control?var=' + id + '&val=' + val); }
 document.querySelectorAll('#menu input:not(#zoom), #menu select').forEach(el => {
   const tampil = el.nextElementSibling;
   if (el.type === 'range') tampil.textContent = el.value;
   el.addEventListener('input', () => { if (el.type === 'range') tampil.textContent = el.value; });
   el.addEventListener('change', () => {
     kirim(el.id, el.type === 'checkbox' ? (el.checked ? 1 : 0) : el.value);
   });
 });
</script>
</body></html>
)rawliteral";

// ================ CAMERA PIN (AI THINKER) ================
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27

#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5

#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

#define FLASH_LED_PIN      4

WebServer controlServer(80);
httpd_handle_t streamServer = NULL;

bool cameraReady = false;
int flashState = 0;

// ================ AUTO-BITRATE ================
// Target ukuran tiap frame (KB). 0 = nonaktif (kehalusan manual dari dashboard).
// Frame yang lebih besar dari target -> kompresi dinaikkan, dan sebaliknya.
volatile int budgetKB = 25;
const int QUALITY_MIN = 4;    // paling halus
const int QUALITY_MAX = 45;   // paling kecil

static void adaptQuality(size_t len, float &avg, uint32_t &lastAdjust) {

  int budget = budgetKB;

  if (budget <= 0) {
    avg = 0;
    return;
  }

  avg = (avg <= 0) ? (float)len : (avg * 0.6f + (float)len * 0.4f);

  uint32_t now = millis();
  if (now - lastAdjust < 250) return;

  sensor_t *s = esp_camera_sensor_get();
  if (!s) return;

  int q = s->status.quality;
  int nq = q;
  float ratio = avg / (budget * 1024.0f);

  if (ratio > 1.5f) nq = q + 4;
  else if (ratio > 1.15f) nq = q + 2;
  else if (ratio < 0.7f) nq = q - 1;

  if (nq < QUALITY_MIN) nq = QUALITY_MIN;
  if (nq > QUALITY_MAX) nq = QUALITY_MAX;

  if (nq != q) {
    s->set_quality(s, nq);
    lastAdjust = now;
    avg = 0;  // ukur ulang setelah kualitas berubah
  }
}

// ================ NOMOR RESOLUSI DASHBOARD -> LIBRARY KAMERA ================
static bool mapFramesize(int id, framesize_t *out) {
  switch (id) {
    case 0:  *out = FRAMESIZE_96X96;   break;  // 96x96
    case 1:  *out = FRAMESIZE_QQVGA;   break;  // 160x120
    case 2:  *out = FRAMESIZE_QCIF;    break;  // 176x144
    case 3:  *out = FRAMESIZE_HQVGA;   break;  // 240x176
    case 4:  *out = FRAMESIZE_240X240; break;  // 240x240
    case 5:  *out = FRAMESIZE_QVGA;    break;  // 320x240
    case 6:  *out = FRAMESIZE_CIF;     break;  // 400x296
    case 7:  *out = FRAMESIZE_HVGA;    break;  // 480x320
    case 8:  *out = FRAMESIZE_VGA;     break;  // 640x480
    case 9:  *out = FRAMESIZE_SVGA;    break;  // 800x600
    case 10: *out = FRAMESIZE_XGA;     break;  // 1024x768
    case 11: *out = FRAMESIZE_HD;      break;  // 1280x720  (16:9)
    case 12: *out = FRAMESIZE_SXGA;    break;  // 1280x1024
    case 13: *out = FRAMESIZE_UXGA;    break;  // 1600x1200
    case 14: *out = FRAMESIZE_FHD;     break;  // 1920x1080 (16:9)
    default: return false;
  }
  return true;
}

// ================ STREAM HANDLER ================
static esp_err_t streamHandler(httpd_req_t *req) {

  esp_err_t result = httpd_resp_set_type(
    req, "multipart/x-mixed-replace;boundary=camframe"
  );

  if (result != ESP_OK) return result;

  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");

  // Kirim paket kecil (header frame) langsung tanpa menunggu
  int sock = httpd_req_to_sockfd(req);
  int one = 1;
  setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

  char header[128];

  float avgLen = 0;
  uint32_t lastAdjust = 0;
  uint32_t statStart = millis();
  uint32_t statFrames = 0;
  size_t statBytes = 0;

  while (true) {

    camera_fb_t *fb = esp_camera_fb_get();

    if (!fb) {
      result = ESP_FAIL;
      break;
    }

    if (fb->format != PIXFORMAT_JPEG) {
      esp_camera_fb_return(fb);
      result = ESP_FAIL;
      break;
    }

    size_t len = fb->len;

    // Pembatas + header dikirim sekaligus (lebih sedikit paket = lebih lancar)
    int headerLen = snprintf(
      header,
      sizeof(header),
      "\r\n--camframe\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
      (unsigned int)len
    );

    result = httpd_resp_send_chunk(req, header, headerLen);

    if (result == ESP_OK) {
      result = httpd_resp_send_chunk(
        req,
        (const char *)fb->buf,
        len
      );
    }

    esp_camera_fb_return(fb);

    if (result != ESP_OK) {
      break;  // klien putus, server bebas untuk koneksi berikutnya
    }

    jumlahFrame++;
    adaptQuality(len, avgLen, lastAdjust);

    // Laporan ke Serial Monitor tiap 5 detik
    statFrames++;
    statBytes += len;
    uint32_t now = millis();

    if (now - statStart >= 5000) {

      sensor_t *s = esp_camera_sensor_get();

      Serial.printf(
        "Stream: %.1f fps, rata-rata %u KB/frame, kehalusan q=%d, target %d KB\n",
        statFrames * 1000.0f / (now - statStart),
        (unsigned)(statBytes / statFrames / 1024),
        s ? (int)s->status.quality : -1,
        (int)budgetKB
      );

      statStart = now;
      statFrames = 0;
      statBytes = 0;
    }
  }

  return result;
}

// ================ START STREAM SERVER ================
void startStreamServer() {

  httpd_config_t config = HTTPD_DEFAULT_CONFIG();

  config.server_port = 81;
  config.ctrl_port = 32769;
  config.max_uri_handlers = 4;
  config.lru_purge_enable = true;

  httpd_uri_t streamUri = {};

  streamUri.uri = "/stream";
  streamUri.method = HTTP_GET;
  streamUri.handler = streamHandler;
  streamUri.user_ctx = NULL;

  if (httpd_start(&streamServer, &config) == ESP_OK) {

    httpd_register_uri_handler(streamServer, &streamUri);

    Serial.println("Stream server started");

  } else {

    Serial.println("Stream server failed");
  }
}

// ================ CORS ================
void addCorsHeaders() {

  controlServer.sendHeader("Access-Control-Allow-Origin", "*");
  controlServer.sendHeader("Access-Control-Allow-Methods", "GET, OPTIONS");
  controlServer.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  controlServer.sendHeader("Cache-Control", "no-store");
}

// ================ FLASH (ON 100% / OFF 0%) ================
void setFlash(bool on) {

  flashState = on ? 1 : 0;
  digitalWrite(FLASH_LED_PIN, on ? HIGH : LOW);
}

// ================ HANDLER PORT 80 ================
void handleRoot() {

  controlServer.send_P(200, "text/html", PAGE);
}

// Halaman bertanya: apakah video masih mengalir?
void handlePing() {

  addCorsHeaders();
  controlServer.send(200, "text/plain", String((unsigned)jumlahFrame));
}

// Tombol "Ganti WiFi" di halaman
void handleGantiWifi() {

  controlServer.send(200, "text/plain", "OK");
  delay(800);
  WiFiManager wm;
  wm.resetSettings();
  delay(200);
  ESP.restart();
}

void handleStatus() {

  char json[160];
  sensor_t *s = esp_camera_sensor_get();

  snprintf(
    json,
    sizeof(json),
    "{\"ok\":%d,\"flash\":%d,\"ip\":\"%s\",\"q\":%d,\"budget\":%d}",
    cameraReady ? 1 : 0,
    flashState,
    WiFi.localIP().toString().c_str(),
    s ? (int)s->status.quality : -1,
    (int)budgetKB
  );

  addCorsHeaders();
  controlServer.send(200, "application/json", json);
}

void handleControl() {

  addCorsHeaders();

  if (!controlServer.hasArg("var") || !controlServer.hasArg("val")) {
    controlServer.send(400, "application/json", "{\"success\":false}");
    return;
  }

  String name = controlServer.arg("var");
  int value = controlServer.arg("val").toInt();
  bool ok = false;

  if (name == "flash") {

    setFlash(value > 0);  // nilai berapa pun di atas 0 = menyala penuh
    ok = true;

  } else if (name == "budget") {

    if (value >= 0 && value <= 300) {
      budgetKB = value;   // 0 = auto-bitrate mati
      ok = true;
    }

  } else {

    sensor_t *s = esp_camera_sensor_get();

    if (s) {

      if (name == "framesize") {

        framesize_t fs;
        if (mapFramesize(value, &fs)) ok = (s->set_framesize(s, fs) == 0);

      } else if (name == "quality" && value >= 4 && value <= 63) {

        budgetKB = 0;   // kualitas diatur manual dari halaman -> auto-bitrate mati
        ok = (s->set_quality(s, value) == 0);

      } else if (name == "brightness" && value >= -2 && value <= 2) {

        ok = (s->set_brightness(s, value) == 0);

      } else if (name == "contrast" && value >= -2 && value <= 2) {

        ok = (s->set_contrast(s, value) == 0);

      } else if (name == "saturation" && value >= -2 && value <= 2) {

        ok = (s->set_saturation(s, value) == 0);

      } else if (name == "vflip" && (value == 0 || value == 1)) {

        ok = (s->set_vflip(s, value) == 0);

      } else if (name == "hmirror" && (value == 0 || value == 1)) {

        ok = (s->set_hmirror(s, value) == 0);
      }
    }
  }

  controlServer.send(
    ok ? 200 : 400,
    "application/json",
    ok ? "{\"success\":true}" : "{\"success\":false}"
  );
}

void handleFlash() {

  addCorsHeaders();

  String state = controlServer.arg("state");

  if (state == "on") {

    setFlash(true);
    controlServer.send(200, "text/plain", "ON");

  } else if (state == "off") {

    setFlash(false);
    controlServer.send(200, "text/plain", "OFF");

  } else {

    controlServer.send(400, "text/plain", "Use state=on or state=off");
  }
}

void handleCapture() {

  camera_fb_t *fb = esp_camera_fb_get();

  if (!fb) {
    controlServer.send(500, "text/plain", "Capture failed");
    return;
  }

  addCorsHeaders();
  controlServer.setContentLength(fb->len);
  controlServer.send(200, "image/jpeg", "");
  controlServer.client().write((const uint8_t *)fb->buf, fb->len);

  esp_camera_fb_return(fb);
}

// Hapus hotspot tersimpan, lalu kamera restart dan membuka portal pengaturan Wi-Fi.
// Buka dari browser: http://IP-KAMERA/wifi-reset?ok=1
void handleWifiReset() {

  addCorsHeaders();

  if (controlServer.arg("ok") != "1") {
    controlServer.send(200, "text/plain", "Untuk menghapus Wi-Fi tersimpan buka: /wifi-reset?ok=1");
    return;
  }

  controlServer.send(
    200,
    "text/plain",
    "Wi-Fi dihapus. Kamera restart, lalu sambungkan HP ke Wi-Fi AAACAM-SETUP."
  );

  delay(800);

  WiFiManager wm;
  wm.resetSettings();

  delay(200);
  ESP.restart();
}

void handleOptions() {

  addCorsHeaders();
  controlServer.send(204);
}

// ================ ALAMAT TETAP .201 ================
// Nomor depan ikut hotspot, nomor belakang = 201 (contoh 192.168.59.201)
void pasangIPTetap() {

  IPAddress gw = WiFi.gatewayIP();
  IPAddress mask = WiFi.subnetMask();
  uint32_t m = (uint32_t)mask;
  uint32_t jaringan = (uint32_t)gw & m;
  uint32_t jumlah = ~__builtin_bswap32(m) + 1;               // jumlah alamat jaringan
  uint32_t nomor = min((uint32_t)nomorIPKamera, jumlah - 4); // hotspot iPhone: alamat terbatas
  IPAddress ip((uint32_t)(jaringan | __builtin_bswap32(nomor)));
  WiFi.config(ip, gw, mask, gw, IPAddress(8, 8, 8, 8));
}

// ================ SETUP ================
void setup() {

  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println("AAACLAN_CAM");

  pinMode(FLASH_LED_PIN, OUTPUT);
  digitalWrite(FLASH_LED_PIN, LOW);

  // -------- CAMERA CONFIG --------
  camera_config_t config = {};

  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;

  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;

  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;

  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;

  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;

  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  // -------- BUFFER --------
  // Ukuran buffer ditentukan saat kamera dinyalakan. Dimulai dari UXGA supaya
  // resolusi tinggi di dashboard tidak terpotong, lalu diturunkan ke VGA setelah init.
  bool hasPSRAM = psramFound();

  if (hasPSRAM) {
    config.frame_size = FRAMESIZE_UXGA;
    config.jpeg_quality = 10;
    config.fb_count = 2;
    config.grab_mode = CAMERA_GRAB_LATEST;
    config.fb_location = CAMERA_FB_IN_PSRAM;
  } else {
    config.frame_size = FRAMESIZE_VGA;
    config.jpeg_quality = 12;
    config.fb_count = 1;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    config.fb_location = CAMERA_FB_IN_DRAM;
  }

  Serial.printf("PSRAM: %s\n", hasPSRAM ? "Detected" : "Not detected");

  // -------- CAMERA INIT --------
  esp_err_t cameraResult = esp_camera_init(&config);

  if (cameraResult != ESP_OK) {

    Serial.printf("Camera init failed: 0x%x\n", cameraResult);
    Serial.println("Cek: Tools > PSRAM = Enabled, board AI Thinker, dan kabel kamera.");
    return;
  }

  cameraReady = true;

  sensor_t *sensor = esp_camera_sensor_get();

  if (sensor) {

    Serial.printf("Camera sensor PID: 0x%04X (OV5640 = 0x5640)\n", sensor->id.PID);

    // Nilai awal, sama dengan bawaan dashboard
    sensor->set_framesize(sensor, FRAMESIZE_QVGA);   // sama dengan pilihan awal di halaman
    sensor->set_quality(sensor, 12);  // titik awal, lalu diatur otomatis oleh auto-bitrate
    sensor->set_brightness(sensor, 1);
    sensor->set_contrast(sensor, 0);
    sensor->set_saturation(sensor, -2);
    sensor->set_vflip(sensor, 1);
    sensor->set_hmirror(sensor, 0);
  }

  // -------- WIFI (WiFiManager) --------
  // Kamera mencoba hotspot yang tersimpan. Jika tidak ketemu atau belum ada,
  // kamera membuat Wi-Fi "AAACAM-SETUP" untuk memilih hotspot baru dari HP.
  WiFi.setHostname("AAACLAN-CAM");  // nama ini tampil di daftar perangkat hotspot
  WiFi.mode(WIFI_STA);

  {
    WiFiManager wm;
    wm.setTitle("AAACLAN CAM");
    wm.setConnectTimeout(20);        // coba hotspot tersimpan selama 20 detik
    wm.setConfigPortalTimeout(120);  // portal aktif 2 menit, lalu WiFi cadangan

    Serial.println("Menyambung ke hotspot tersimpan... (gagal -> WiFi AAACAM-SETUP)");
    modeCadangan = !wm.autoConnect(PORTAL_NAME, PORTAL_PASSWORD);
  }

  if (modeCadangan) {

    // Tidak ada hotspot & portal tidak diisi -> WiFi sendiri supaya video tetap jalan
    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP);
    WiFi.softAPConfig(IPAddress(192,168,4,1), IPAddress(192,168,4,1), IPAddress(255,255,255,0));
    WiFi.softAP(CADANGAN_SSID, CADANGAN_PASSWORD, 11);
    WiFi.setSleep(false);
    Serial.printf("CADANGAN: masuk WiFi %s lalu buka http://192.168.4.1\n", CADANGAN_SSID);

  } else {

    WiFi.setSleep(false);                   // matikan hemat daya Wi-Fi agar video lancar
    WiFi.setTxPower(WIFI_POWER_19_5dBm);    // daya pancar maksimum
    WiFi.setAutoReconnect(true);
    pasangIPTetap();
    Serial.printf("WiFi connected: %s (sinyal %d dBm)\n", WiFi.SSID().c_str(), WiFi.RSSI());
  }

  // -------- ROUTE --------
  controlServer.on("/", HTTP_GET, handleRoot);
  controlServer.on("/status", HTTP_GET, handleStatus);
  controlServer.on("/control", HTTP_GET, handleControl);
  controlServer.on("/flash", HTTP_GET, handleFlash);
  controlServer.on("/capture", HTTP_GET, handleCapture);
  controlServer.on("/wifi-reset", HTTP_GET, handleWifiReset);
  controlServer.on("/ping", HTTP_GET, handlePing);
  controlServer.on("/gantiwifi", HTTP_GET, handleGantiWifi);
  controlServer.on("/control", HTTP_OPTIONS, handleOptions);
  controlServer.on("/flash", HTTP_OPTIONS, handleOptions);
  controlServer.begin();

  startStreamServer();

  Serial.println();
  Serial.println("==============================================");
  Serial.print("BUKA KAMERA      : http://");
  Serial.println(modeCadangan ? WiFi.softAPIP() : WiFi.localIP());
  Serial.print("Tes foto         : http://");
  Serial.print(WiFi.localIP());
  Serial.println("/capture");
  Serial.print("Ganti hotspot    : http://");
  Serial.print(WiFi.localIP());
  Serial.println("/wifi-reset?ok=1");
  Serial.println("==============================================");
}

// ================ LOOP ================
void loop() {

  if (!cameraReady) {

    Serial.println("Kamera belum siap. Perbaiki error di atas lalu upload ulang.");
    delay(5000);
    return;
  }

  controlServer.handleClient();

  if (modeCadangan) { delay(2); return; }   // WiFi cadangan: tidak perlu cek hotspot

  // Jika hotspot hilang lebih dari 30 detik (mis. hotspot diganti), restart supaya
  // kamera mencoba lagi dan membuka portal pengaturan Wi-Fi bila hotspot lama tidak ada.
  static unsigned long lastCheck = 0;
  static unsigned long lostSince = 0;

  if (millis() - lastCheck > 2000) {

    lastCheck = millis();

    if (WiFi.status() == WL_CONNECTED) {

      lostSince = 0;

    } else if (lostSince == 0) {

      lostSince = millis();
      Serial.println("WiFi putus, menyambung ulang...");

    } else if (millis() - lostSince > 30000) {

      Serial.println("Hotspot tidak ditemukan. Restart untuk membuka portal Wi-Fi...");
      delay(500);
      ESP.restart();
    }
  }

  delay(2);
}