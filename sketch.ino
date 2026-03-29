#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// replace with your wifi info
static const char *WIFI_SSID = "your_ssid";
static const char *WIFI_PASS = "your_password";

static const int PRINTER_RX_PIN = 18;
static const int PRINTER_TX_PIN = 17;
static const uint32_t PRINTER_BAUD = 9600;

static const int CMC_MIN = 0;
static const int CMC_MAX = 16;
static const bool PRINT_QR = false;
static const bool PRINT_SCRYFALL_URI = false;

HardwareSerial PrinterSerial(1);
WebServer server(80);

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define OLED_ADDRESS 0x3C

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);

String lastStatus = "Booting";
String lastPrintedName = "None";
String lastPrintedCmc = "-";
String deviceIp = "Not connected";
String connectedSsid = "Not connected";

struct CardFace {
  String name;
  String manaCost;
  String typeLine;
  String oracleText;
  String power;
  String toughness;
  String loyalty;
};

struct CardData {
  String name;
  String manaCost;
  String typeLine;
  String oracleText;
  String power;
  String toughness;
  String loyalty;
  String scryfallUri;
  String imageUrl;
  String layout;
  bool isDoubleFaced;
  CardFace front;
  CardFace back;
};

int wrapText(const String &text, String lines[], int maxLines, int maxWidth);

void drawWrappedText(int16_t x, int16_t y, const String &text, int lineHeight, int maxCharsPerLine, int maxLines) {
  String lines[10];
  int count = wrapText(text, lines, maxLines, maxCharsPerLine);
  for (int i = 0; i < count; i++) {
    display.setCursor(x, y + (i * lineHeight));
    display.print(lines[i]);
  }
}

void drawScreen() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);

  display.setCursor(0, 0);
  display.println("Momir Printer");
  display.println("------------");

  display.print("WiFi: ");
  if (connectedSsid.length() > 14) {
    display.println(connectedSsid.substring(0, 14));
  } else {
    display.println(connectedSsid);
  }

  display.print("IP: ");
  display.println(deviceIp);

  display.print("CMC: ");
  display.println(lastPrintedCmc);

  display.println("Status:");
  drawWrappedText(0, 48, lastStatus, 8, 21, 2);

  display.display();
}

void updateStatus(const String &status) {
  lastStatus = status;
  drawScreen();
}

String htmlEscape(String s) {
  s.replace("&", "&amp;");
  s.replace("<", "&lt;");
  s.replace(">", "&gt;");
  s.replace("\"", "&quot;");
  s.replace("'", "&#39;");
  return s;
}

String urlEncodeSimple(const String &value) {
  String out;
  out.reserve(value.length() * 3);

  for (size_t i = 0; i < value.length(); i++) {
    char c = value[i];
    if ((c >= 'a' && c <= 'z') ||
        (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else if (c == ' ') {
      out += "%20";
    } else {
      char buf[4];
      snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
      out += buf;
    }
  }

  return out;
}

String sanitizeText(String s) {
  s.replace("\r", "");
  s.replace("\u2014", "-");
  s.replace("\u2022", "*");
  s.replace("\u2212", "-");
  s.replace("\u00E6", "ae");
  s.replace("\u00C6", "AE");
  s.replace("\u2018", "'");
  s.replace("\u2019", "'");
  s.replace("\u201C", "\"");
  s.replace("\u201D", "\"");
  s.replace("{T}", "[T]");
  s.replace("{Q}", "[Q]");
  s.replace("{E}", "[E]");
  return s;
}

String manaCostToAscii(String s) {
  s = sanitizeText(s);
  s.replace("{", "[");
  s.replace("}", "]");
  return s;
}

String dividerLine(int chars = 32) {
  String s;
  s.reserve(chars);
  for (int i = 0; i < chars; i++) s += '-';
  return s;
}

int wrapText(const String &text, String lines[], int maxLines, int maxWidth) {
  int count = 0;
  String current;
  String token;

  for (size_t i = 0; i <= text.length(); i++) {
    char c = (i < text.length()) ? text[i] : ' ';

    if (c == '\n') {
      if (token.length()) {
        String candidate = current.length() ? current + " " + token : token;
        if ((int)candidate.length() <= maxWidth) {
          current = candidate;
        } else {
          if (current.length() && count < maxLines) lines[count++] = current;
          current = token;
        }
        token = "";
      }
      if (current.length() && count < maxLines) lines[count++] = current;
      current = "";
      continue;
    }

    if (c == ' ') {
      if (token.length()) {
        String candidate = current.length() ? current + " " + token : token;
        if ((int)candidate.length() <= maxWidth) {
          current = candidate;
        } else {
          if (current.length() && count < maxLines) lines[count++] = current;
          current = token;
        }
        token = "";
      }
    } else {
      token += c;
    }
  }

  if (current.length() && count < maxLines) lines[count++] = current;
  return count;
}

String getImageUrlFromDoc(JsonDocument &doc) {
  if (doc["image_uris"].is<JsonObject>()) {
    const char *png = doc["image_uris"]["png"] | "";
    if (strlen(png) > 0) return String(png);

    const char *large = doc["image_uris"]["large"] | "";
    if (strlen(large) > 0) return String(large);

    const char *normal = doc["image_uris"]["normal"] | "";
    if (strlen(normal) > 0) return String(normal);

    const char *art = doc["image_uris"]["art_crop"] | "";
    if (strlen(art) > 0) return String(art);
  }

  if (doc["card_faces"].is<JsonArray>()) {
    JsonArray faces = doc["card_faces"].as<JsonArray>();

    for (JsonObject face : faces) {
      if (face["image_uris"].is<JsonObject>()) {
        const char *png = face["image_uris"]["png"] | "";
        if (strlen(png) > 0) return String(png);

        const char *large = face["image_uris"]["large"] | "";
        if (strlen(large) > 0) return String(large);

        const char *normal = face["image_uris"]["normal"] | "";
        if (strlen(normal) > 0) return String(normal);

        const char *art = face["image_uris"]["art_crop"] | "";
        if (strlen(art) > 0) return String(art);
      }
    }
  }

  return "";
}

void printerWriteRaw(const uint8_t *data, size_t len) {
  PrinterSerial.write(data, len);
  PrinterSerial.flush();
}

void printerCommand(uint8_t a, uint8_t b, uint8_t c) {
  uint8_t cmd[3] = {a, b, c};
  printerWriteRaw(cmd, sizeof(cmd));
}

void printerReset() {
  uint8_t cmd[] = {0x1B, 0x40};
  printerWriteRaw(cmd, sizeof(cmd));
}

void printerAlignLeft() {
  printerCommand(0x1B, 0x61, 0x00);
}

void printerAlignCenter() {
  printerCommand(0x1B, 0x61, 0x01);
}

void printerBold(bool on) {
  printerCommand(0x1B, 0x45, on ? 0x01 : 0x00);
}

void printerLarge(bool on) {
  printerCommand(0x1D, 0x21, on ? 0x11 : 0x00);
}

void printerFeed(uint8_t lines = 1) {
  uint8_t cmd[] = {0x1B, 0x64, lines};
  printerWriteRaw(cmd, sizeof(cmd));
}

void printerCutPartial() {
  uint8_t cmd[] = {0x1D, 0x56, 0x01};
  printerWriteRaw(cmd, sizeof(cmd));
}

void printerLine(const String &s = "") {
  PrinterSerial.print(s);
  PrinterSerial.print("\n");
}

void printerLineRight(const String &s, int widthChars = 32) {
  int pad = widthChars - s.length();
  if (pad < 0) pad = 0;

  String line;
  line.reserve(widthChars);

  for (int i = 0; i < pad; i++) {
    line += ' ';
  }

  line += s;
  printerLine(line);
}

void printWrappedBlock(const String &text, int widthChars = 32) {
  String normalized = sanitizeText(text);
  String lines[64];
  int count = wrapText(normalized, lines, 64, widthChars);
  for (int i = 0; i < count; i++) {
    printerLine(lines[i]);
  }
}

void printStatsLine(const String &power, const String &toughness, const String &loyalty) {
  if (power.length() && toughness.length()) {
    printerLineRight(power + "/" + toughness, 32);
  } else if (loyalty.length()) {
    printerLineRight("Loyalty " + loyalty, 32);
  }
}

void printFace(const CardFace &face) {
  printerBold(true);
  printerLine(face.name + (face.manaCost.length() ? " " + face.manaCost : ""));
  printerBold(false);

  printerLine("");
  printerLine(face.typeLine);

  if (face.oracleText.length()) {
    printerLine("");
    printWrappedBlock(face.oracleText, 32);
  }

  if ((face.power.length() && face.toughness.length()) || face.loyalty.length()) {
    printerLine("");
    printStatsLine(face.power, face.toughness, face.loyalty);
  }
}

void printSingleFaceCard(const CardData &card) {
  printerBold(true);
  printerLine(card.name + (card.manaCost.length() ? " " + card.manaCost : ""));
  printerBold(false);

  printerLine("");
  printerLine(card.typeLine);

  if (card.oracleText.length()) {
    printerLine("");
    printWrappedBlock(card.oracleText, 32);
  }

  if ((card.power.length() && card.toughness.length()) || card.loyalty.length()) {
    printerLine("");
    printStatsLine(card.power, card.toughness, card.loyalty);
  }
}

void printCardReceipt(const CardData &card, int cmc) {
  printerReset();
  delay(100);
  printerCommand(0x1B, 0x74, 0x00);
  printerCommand(0x1B, 0x52, 0x00);
  printerAlignLeft();
  printerBold(false);
  printerLarge(false);

  if (card.isDoubleFaced) {
    printFace(card.front);
    printerLine("");
    printerLine(dividerLine());
    printerLine("");
    printFace(card.back);
  } else {
    printSingleFaceCard(card);
  }

  if (PRINT_SCRYFALL_URI && card.scryfallUri.length()) {
    printerLine("");
    printerLine("");
    printWrappedBlock(card.scryfallUri, 32);
  }

  printerLine("");
  printerFeed(3);
  printerCutPartial();
  printerAlignLeft();
}

String buildRandomCreatureUrl(int cmc) {
  String query = "game:paper t:creature cmc=" + String(cmc);
  return "https://api.scryfall.com/cards/random?q=" + urlEncodeSimple(query);
}

bool fetchRandomCardByCmc(int cmc, CardData &card, String &error) {
  if (WiFi.status() != WL_CONNECTED) {
    error = "Wi-Fi not connected";
    return false;
  }

  HTTPClient http;
  String url = buildRandomCreatureUrl(cmc);

  http.begin(url);
  http.setTimeout(15000);
  http.addHeader("Accept", "application/json");
  http.addHeader("User-Agent", "momir-esp32s3-web-printer/1.1");

  int httpCode = http.GET();
  if (httpCode <= 0) {
    error = "HTTP error " + String(httpCode);
    http.end();
    return false;
  }

  if (httpCode == 404) {
    error = "No creature found at CMC " + String(cmc);
    http.end();
    return false;
  }

  if (httpCode != 200) {
    error = "Scryfall status " + String(httpCode);
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();

  DynamicJsonDocument doc(65536);
  DeserializationError jsonError = deserializeJson(doc, payload);
  if (jsonError) {
    error = "JSON parse failed";
    return false;
  }

  card.name = sanitizeText(doc["name"] | "Unknown");
  card.manaCost = manaCostToAscii(doc["mana_cost"] | "");
  card.typeLine = sanitizeText(doc["type_line"] | "");
  card.oracleText = sanitizeText(doc["oracle_text"] | "");
  card.power = sanitizeText(doc["power"] | "");
  card.toughness = sanitizeText(doc["toughness"] | "");
  card.loyalty = sanitizeText(doc["loyalty"] | "");
  card.scryfallUri = String((const char *)(doc["scryfall_uri"] | ""));
  card.imageUrl = getImageUrlFromDoc(doc);
  card.layout = String((const char *)(doc["layout"] | ""));
  card.isDoubleFaced = false;

  card.front = {};
  card.back = {};

  if (doc["card_faces"].is<JsonArray>()) {
    JsonArray faces = doc["card_faces"].as<JsonArray>();

    if (faces.size() >= 1) {
      JsonObject f0 = faces[0];
      card.front.name = sanitizeText(f0["name"] | card.name);
      card.front.manaCost = manaCostToAscii(f0["mana_cost"] | "");
      card.front.typeLine = sanitizeText(f0["type_line"] | "");
      card.front.oracleText = sanitizeText(f0["oracle_text"] | "");
      card.front.power = sanitizeText(f0["power"] | "");
      card.front.toughness = sanitizeText(f0["toughness"] | "");
      card.front.loyalty = sanitizeText(f0["loyalty"] | "");
    }

    if (faces.size() >= 2) {
      JsonObject f1 = faces[1];
      card.back.name = sanitizeText(f1["name"] | "");
      card.back.manaCost = manaCostToAscii(f1["mana_cost"] | "");
      card.back.typeLine = sanitizeText(f1["type_line"] | "");
      card.back.oracleText = sanitizeText(f1["oracle_text"] | "");
      card.back.power = sanitizeText(f1["power"] | "");
      card.back.toughness = sanitizeText(f1["toughness"] | "");
      card.back.loyalty = sanitizeText(f1["loyalty"] | "");
      card.isDoubleFaced = true;
    }
  }

  return true;
}

void sendJsonError(int statusCode, const String &message) {
  StaticJsonDocument<256> doc;
  doc["error"] = message;
  String out;
  serializeJson(doc, out);
  server.send(statusCode, "application/json", out);
}

void sendCardJson(const CardData &card, int cmc) {
  DynamicJsonDocument doc(12288);

  doc["name"] = card.name;
  doc["mana_cost"] = card.manaCost;
  doc["type_line"] = card.typeLine;
  doc["oracle_text"] = card.oracleText;
  doc["power"] = card.power;
  doc["toughness"] = card.toughness;
  doc["loyalty"] = card.loyalty;
  doc["scryfall_uri"] = card.scryfallUri;
  doc["image_url"] = card.imageUrl;
  doc["is_double_faced"] = card.isDoubleFaced;
  doc["cmc"] = cmc;

  if (card.isDoubleFaced) {
    JsonObject front = doc.createNestedObject("front");
    front["name"] = card.front.name;
    front["mana_cost"] = card.front.manaCost;
    front["type_line"] = card.front.typeLine;
    front["oracle_text"] = card.front.oracleText;
    front["power"] = card.front.power;
    front["toughness"] = card.front.toughness;
    front["loyalty"] = card.front.loyalty;

    JsonObject back = doc.createNestedObject("back");
    back["name"] = card.back.name;
    back["mana_cost"] = card.back.manaCost;
    back["type_line"] = card.back.typeLine;
    back["oracle_text"] = card.back.oracleText;
    back["power"] = card.back.power;
    back["toughness"] = card.back.toughness;
    back["loyalty"] = card.back.loyalty;
  }

  String out;
  serializeJson(doc, out);

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

String buildPage() {
  String html;
  html.reserve(12000);

  html += "<!doctype html><html><head><meta charset='utf-8'>";
  html += "<meta name='viewport' content='width=device-width,initial-scale=1'>";
  html += "<title>Momir Basic Printer</title>";
  html += "<style>";
  html += "body{font-family:Arial,Helvetica,sans-serif;background:#111827;color:#f9fafb;margin:0;padding:24px;}";
  html += ".wrap{max-width:900px;margin:0 auto;}";
  html += ".card{background:#1f2937;border:1px solid #374151;border-radius:12px;padding:20px;margin-bottom:18px;}";
  html += "h1,h2,h3{margin-top:0;}";
  html += "label{display:block;margin-bottom:8px;font-weight:bold;}";
  html += "input[type=range]{width:100%;margin:12px 0 4px 0;}";
  html += "button{margin-top:14px;padding:14px 18px;font-size:18px;font-weight:bold;border:0;border-radius:10px;background:#2563eb;color:#fff;cursor:pointer;width:100%;}";
  html += "button:hover{background:#1d4ed8;}";
  html += ".button-secondary{background:#059669;}";
  html += ".button-secondary:hover{background:#047857;}";
  html += ".grid{display:grid;grid-template-columns:1fr 1fr;gap:18px;}";
  html += ".muted{color:#9ca3af;font-size:14px;}";
  html += ".art{width:100%;border-radius:12px;display:none;background:#0b1220;border:1px solid #374151;}";
  html += ".pre{white-space:pre-line;line-height:1.4;}";
  html += ".hidden{display:none;}";
  html += "@media(max-width:800px){.grid{grid-template-columns:1fr;}}";
  html += "</style></head><body><div class='wrap'>";

  html += "<div class='card'><h1>ESP32 Momir Basic Printer</h1>";
  html += "<p class='muted'>Fetch a random creature from Scryfall, show the art in your browser, and print the receipt from the ESP32.</p></div>";

  html += "<div class='card'>";
  html += "<label for='cmc'>Converted Mana Cost: <span id='cmcValue'>3</span></label>";
  html += "<input id='cmc' type='range' min='" + String(CMC_MIN) + "' max='" + String(CMC_MAX) + "' value='3' step='1'>";
  html += "<div class='muted' style='display:flex;justify-content:space-between;margin-top:6px;'><span>" + String(CMC_MIN) + "</span><span>" + String(CMC_MAX) + "</span></div>";
  html += "<button onclick='loadCard(false)'>Load Random Creature</button>";
  html += "<button class='button-secondary' onclick='loadCard(true)'>Load and Print</button>";
  html += "</div>";

  html += "<div class='card hidden' id='resultCard'>";
  html += "<div class='grid'>";
  html += "<div>";
  html += "<img id='cardImage' class='art' alt='Card art'>";
  html += "</div>";
  html += "<div>";
  html += "<h2 id='cardName'></h2>";
  html += "<div><strong>Mana Cost:</strong> <span id='manaCost'></span></div>";
  html += "<div><strong>Type:</strong> <span id='typeLine'></span></div>";
  html += "<div id='statsRow' class='hidden'><strong>Stats:</strong> <span id='statsText'></span></div>";
  html += "<div style='margin-top:12px;'><strong>Oracle Text</strong></div>";
  html += "<div id='oracleText' class='pre'></div>";
  html += "<div style='margin-top:12px;'><a id='scryfallLink' target='_blank' rel='noopener noreferrer' href='#' style='color:#93c5fd;'>Open on Scryfall</a></div>";
  html += "</div>";
  html += "</div>";
  html += "</div>";

  html += "<script>";
  html += "function setStatus(msg){}";
  html += "const cmcSlider=document.getElementById('cmc');cmcSlider.addEventListener('input',function(){document.getElementById('cmcValue').textContent=this.value;});";
  html += "function showCard(card){";
  html += "document.getElementById('resultCard').classList.remove('hidden');";
  html += "document.getElementById('cardName').textContent=card.name||'';";
  html += "document.getElementById('manaCost').textContent=card.mana_cost||'';";
  html += "document.getElementById('typeLine').textContent=card.type_line||'';";
  html += "document.getElementById('oracleText').textContent=card.oracle_text||'';";
  html += "document.getElementById('scryfallLink').href=card.scryfall_uri||'#';";
  html += "const stats=[];";
  html += "if(card.power && card.toughness){stats.push(card.power + '/' + card.toughness);}";
  html += "if(card.loyalty){stats.push('Loyalty ' + card.loyalty);}";
  html += "const statsRow=document.getElementById('statsRow');";
  html += "if(stats.length){document.getElementById('statsText').textContent=stats.join(' | ');statsRow.classList.remove('hidden');}else{statsRow.classList.add('hidden');document.getElementById('statsText').textContent='';}";
  html += "const img=document.getElementById('cardImage');";
  html += "if(card.image_url){img.src=card.image_url;img.style.display='block';}else{img.removeAttribute('src');img.style.display='none';}";
  html += "}";
  html += "async function loadCard(doPrint){";
  html += "const cmc=document.getElementById('cmc').value;";
  html += "setStatus(doPrint ? 'Loading and printing...' : 'Loading...');";
  html += "try{";
  html += "const response=await fetch('/card?cmc=' + encodeURIComponent(cmc) + '&print=' + (doPrint ? '1' : '0'));";
  html += "const data=await response.json();";
  html += "if(!response.ok || data.error){throw new Error(data.error || ('HTTP ' + response.status));}";
  html += "showCard(data);";
  html += "if(doPrint){";
  html += "setStatus('Printed ' + (data.name||'card') + ' at CMC ' + String(data.cmc||cmc));";
  html += "}else{";
  html += "setStatus('Loaded ' + (data.name||'card') + ' at CMC ' + String(data.cmc||cmc));";
  html += "}";
  html += "}catch(err){setStatus('Failed: ' + err.message);}}";
  html += "</script>";

  html += "</div></body></html>";
  return html;
}

void handleRoot() {
  server.send(200, "text/html", buildPage());
}

void handleCard() {
  if (!server.hasArg("cmc")) {
    updateStatus("Missing CMC value");
    sendJsonError(400, "Missing CMC value");
    return;
  }

  int cmc = server.arg("cmc").toInt();
  if (cmc < CMC_MIN || cmc > CMC_MAX) {
    updateStatus("CMC must be between " + String(CMC_MIN) + " and " + String(CMC_MAX));
    sendJsonError(400, "CMC must be between " + String(CMC_MIN) + " and " + String(CMC_MAX));
    return;
  }

  bool shouldPrint = server.hasArg("print") && server.arg("print") == "1";

  CardData card;
  String error;

  updateStatus("Fetching CMC " + String(cmc) + "...");

  if (!fetchRandomCardByCmc(cmc, card, error)) {
    updateStatus(error);
    sendJsonError(500, error);
    return;
  }

  if (shouldPrint) {
    printCardReceipt(card, cmc);
    lastPrintedCmc = String(cmc);
    lastPrintedName = card.name;
    updateStatus("Printed " + card.name + " at CMC " + String(cmc));
  } else {
    updateStatus("Loaded " + card.name + " at CMC " + String(cmc));
  }

  sendCardJson(card, cmc);
}

void handlePrint() {
  if (!server.hasArg("cmc")) {
    updateStatus("Missing CMC value");
    sendJsonError(400, "Missing CMC value");
    return;
  }

  int cmc = server.arg("cmc").toInt();
  if (cmc < CMC_MIN || cmc > CMC_MAX) {
    updateStatus("CMC must be between " + String(CMC_MIN) + " and " + String(CMC_MAX));
    sendJsonError(400, "CMC must be between " + String(CMC_MIN) + " and " + String(CMC_MAX));
    return;
  }

  CardData card;
  String error;

  updateStatus("Fetching and printing CMC " + String(cmc) + "...");

  if (!fetchRandomCardByCmc(cmc, card, error)) {
    updateStatus(error);
    sendJsonError(500, error);
    return;
  }

  printCardReceipt(card, cmc);
  lastPrintedCmc = String(cmc);
  lastPrintedName = card.name;
  updateStatus("Printed " + card.name + " at CMC " + String(cmc));

  sendCardJson(card, cmc);
}

void handleNotFound() {
  server.send(404, "text/plain", "Not found");
}

void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  updateStatus("Connecting to Wi-Fi");

  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    if (millis() - start > 20000) {
      updateStatus("Wi-Fi connection failed");
      return;
    }
  }

  connectedSsid = WiFi.SSID();
  deviceIp = WiFi.localIP().toString();
  updateStatus("Ready at http://" + deviceIp + "/");
}

void setup() {
  Serial.begin(115200);
  delay(300);

  Wire.begin();
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("SSD1306 init failed");
  } else {
    display.clearDisplay();
    display.display();
    drawScreen();
  }

  PrinterSerial.begin(PRINTER_BAUD, SERIAL_8N1, PRINTER_RX_PIN, PRINTER_TX_PIN);
  delay(200);
  printerReset();
  delay(100);
  printerAlignLeft();
  printerBold(false);
  printerLarge(false);
  printerCommand(0x1B, 0x74, 0x00);
  printerCommand(0x1B, 0x52, 0x00);

  connectWifi();

  server.on("/", HTTP_GET, handleRoot);
  server.on("/card", HTTP_GET, handleCard);
  server.on("/print", HTTP_GET, handlePrint);
  server.onNotFound(handleNotFound);
  server.begin();

  Serial.println();
  Serial.println("Momir Basic Printer Web UI started");
  Serial.println(lastStatus);
  drawScreen();
}

void loop() {
  server.handleClient();
}
