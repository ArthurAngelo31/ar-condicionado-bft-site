/*
  Firmware ESP32 - Controle de Ar-condicionado via IR (BFT)
  Sala: LABORATÓRIO - testando unidade PHILCO

  Bibliotecas (Arduino IDE > Gerenciador de Bibliotecas):
    - WiFiManager (tzapu)
    - IRremoteESP8266 (crankyoldgit)
    - ArduinoJson (bblanchon, v7+)
  Placa: qualquer ESP32 (ex: "ESP32 Dev Module")

  HARDWARE ATUAL (ver HANDOFF.md pra histórico completo):
  LED IR ligado DIRETO no GPIO25 através de um resistor de 150ohm (sem
  transistor — o transistor C945 que estava no circuito não funcionou e
  foi removido como parte do diagnóstico). Ligação:
    GPIO25 --[resistor 150ohm]-- anodo do LED IR
    GND    ----------------------- catodo do LED IR
*/

#include <WiFi.h>
#include <WiFiManager.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <IRremoteESP8266.h>
#include <IRac.h>
#include <IRutils.h>

// ===================== CONFIGURAÇÃO =====================
const int SALA_ID = 6;                 // id da sala "Laboratório" cadastrada no app
const uint16_t IR_LED_PIN = 25;        // GPIO -> resistor 150ohm -> anodo do LED IR
const char* ADMIN_SENHA = "admin123";  // mesma senha mock do app, pode trocar
const char* WIFI_PORTAL_SSID = "BFT-ESP-Setup";
const char* WIFI_PORTAL_SENHA = "bft12345"; // mínimo 8 caracteres

// Philco (rebrandeado) -> sem certeza absoluta do protocolo. COOLIX é a aposta
// mais comum pra splits genéricos vendidos no Brasil. Confirma pelo menu Serial.
decode_type_t acProtocol = decode_type_t::COOLIX;

// ===================== ESTADO =====================
// "ligado"/"temperatura" são o ÚLTIMO comando que o ESP mandou por IR.
// IR não tem retorno: o app nunca sabe o estado real do aparelho, só o que foi enviado.
bool ligado = false;
int temperatura = 22;
String currentToken = "";

struct Agenda {
  bool ativa = false;
  String horaLigar = "07:00";
  String horaDesligar = "18:00";
  bool diasAtivos[5] = {true, true, true, true, true};
  int tempLigar = 22;
};
Agenda agenda;
String agendaUltimoDisparo = "";

WebServer server(80);
IRac ac(IR_LED_PIN);
Preferences prefs;

// ===================== CORS (o app roda em outra origem) =====================
void addCors() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type, X-Admin-Token");
}

void handlePreflight() {
  addCors();
  server.send(204);
}

void enviarJson(int codigo, JsonDocument& doc) {
  addCors();
  String out;
  serializeJson(doc, out);
  server.send(codigo, "application/json", out);
}

void enviarErro(int codigo, const String& msg) {
  JsonDocument doc;
  doc["erro"] = msg;
  enviarJson(codigo, doc);
}

bool autenticado() {
  if (currentToken == "") return false;
  return server.header("X-Admin-Token") == currentToken;
}

// ===================== PERSISTÊNCIA DA AGENDA (sobrevive a reboot) =====================
void salvarAgenda() {
  prefs.begin("bft", false);
  prefs.putBool("ativa", agenda.ativa);
  prefs.putString("on", agenda.horaLigar);
  prefs.putString("off", agenda.horaDesligar);
  prefs.putInt("temp", agenda.tempLigar);
  uint8_t mascara = 0;
  for (int i = 0; i < 5; i++) if (agenda.diasAtivos[i]) mascara |= (1 << i);
  prefs.putUChar("dias", mascara);
  prefs.end();
}

void carregarAgenda() {
  prefs.begin("bft", true);
  agenda.ativa = prefs.getBool("ativa", false);
  agenda.horaLigar = prefs.getString("on", "07:00");
  agenda.horaDesligar = prefs.getString("off", "18:00");
  agenda.tempLigar = prefs.getInt("temp", 22);
  uint8_t mascara = prefs.getUChar("dias", 0b11111);
  for (int i = 0; i < 5; i++) agenda.diasAtivos[i] = mascara & (1 << i);
  prefs.end();
}

// ===================== IR =====================
void enviarComandoAc(bool on, int temp, decode_type_t protocolo) {
  ac.next.protocol = protocolo;
  ac.next.model = -1;
  ac.next.power = on;
  ac.next.mode = on ? stdAc::opmode_t::kCool : stdAc::opmode_t::kOff;
  ac.next.celsius = true;
  ac.next.degrees = temp;
  ac.next.fanspeed = stdAc::fanspeed_t::kAuto;
  ac.next.swingv = stdAc::swingv_t::kOff;
  ac.next.swingh = stdAc::swingh_t::kOff;
  ac.next.light = false;
  ac.next.beep = false;
  ac.next.econo = false;
  ac.next.filter = false;
  ac.next.turbo = false;
  ac.next.quiet = false;
  ac.next.sleep = -1;
  ac.next.clock = -1;
  ac.next.clean = false;
  ac.sendAc(ac.next, nullptr); // nullptr = sem comparação, sempre transmite

  Serial.printf("[IR] protocolo=%s power=%s temp=%d\n",
                typeToString(protocolo).c_str(), on ? "ON" : "OFF", temp);
}

void aplicarEstado() {
  enviarComandoAc(ligado, temperatura, acProtocol);
}

// ===================== HANDLERS HTTP =====================
void handleEstado() {
  JsonDocument doc;
  doc["id"] = SALA_ID;
  doc["ligado"] = ligado;
  doc["temperatura"] = temperatura;
  enviarJson(200, doc);
}

void handleLigar() {
  JsonDocument body;
  DeserializationError err = deserializeJson(body, server.arg("plain"));
  int temp = (!err && body["temperatura"].is<int>()) ? (int)body["temperatura"] : temperatura;
  if (temp < 18 || temp > 24) { enviarErro(400, "Temperatura inválida"); return; }

  ligado = true;
  temperatura = temp;
  aplicarEstado();

  JsonDocument doc;
  doc["id"] = SALA_ID;
  doc["ligado"] = true;
  doc["temperatura"] = temperatura;
  enviarJson(200, doc);
}

void handleDesligar() {
  ligado = false;
  aplicarEstado();

  JsonDocument doc;
  doc["id"] = SALA_ID;
  doc["ligado"] = false;
  doc["temperatura"] = temperatura;
  enviarJson(200, doc);
}

void handleTemperatura() {
  JsonDocument body;
  DeserializationError err = deserializeJson(body, server.arg("plain"));
  if (err || !body["temperatura"].is<int>()) { enviarErro(400, "JSON inválido"); return; }
  int temp = body["temperatura"];
  if (temp < 18 || temp > 24) { enviarErro(400, "Temperatura inválida"); return; }
  if (!ligado) { enviarErro(409, "Sala desligada"); return; }

  temperatura = temp;
  aplicarEstado();

  JsonDocument doc;
  doc["id"] = SALA_ID;
  doc["ligado"] = ligado;
  doc["temperatura"] = temperatura;
  enviarJson(200, doc);
}

void handleLogin() {
  JsonDocument body;
  DeserializationError err = deserializeJson(body, server.arg("plain"));
  String senha = (!err && body["senha"].is<const char*>()) ? body["senha"].as<String>() : "";
  if (senha != ADMIN_SENHA) { enviarErro(401, "Senha incorreta"); return; }

  currentToken = "esp-" + String(millis()) + "-" + String(random(1000, 9999));
  JsonDocument doc;
  doc["token"] = currentToken;
  enviarJson(200, doc);
}

void handleGetAgenda() {
  if (!autenticado()) { enviarErro(401, "Não autenticado"); return; }
  JsonDocument doc;
  doc["ativa"] = agenda.ativa;
  doc["horaLigar"] = agenda.horaLigar;
  doc["horaDesligar"] = agenda.horaDesligar;
  JsonArray dias = doc["diasAtivos"].to<JsonArray>();
  for (int i = 0; i < 5; i++) dias.add(agenda.diasAtivos[i]);
  doc["tempLigar"] = agenda.tempLigar;
  enviarJson(200, doc);
}

void handleSetAgenda() {
  if (!autenticado()) { enviarErro(401, "Não autenticado"); return; }
  JsonDocument body;
  DeserializationError err = deserializeJson(body, server.arg("plain"));
  if (err) { enviarErro(400, "JSON inválido"); return; }

  agenda.ativa = body["ativa"] | false;
  agenda.horaLigar = String((const char*)(body["horaLigar"] | "07:00"));
  agenda.horaDesligar = String((const char*)(body["horaDesligar"] | "18:00"));
  agenda.tempLigar = body["tempLigar"] | 22;
  if (body["diasAtivos"].is<JsonArray>()) {
    JsonArray dias = body["diasAtivos"];
    for (int i = 0; i < 5 && i < (int)dias.size(); i++) agenda.diasAtivos[i] = dias[i];
  }

  salvarAgenda();
  agendaUltimoDisparo = "";

  JsonDocument doc;
  doc["ok"] = true;
  enviarJson(200, doc);
}

void handleWifiReset() {
  addCors();
  server.send(200, "text/plain", "Resetando WiFi. Conecte na rede BFT-ESP-Setup para reconfigurar.");
  delay(500);
  WiFiManager wm;
  wm.resetSettings();
  ESP.restart();
}

// ===================== SCHEDULER (equivalente real do scheduler.js mock) =====================
void checarAgenda() {
  if (!agenda.ativa) return;

  time_t agora = time(nullptr);
  struct tm t;
  localtime_r(&agora, &t);

  int idxDia = t.tm_wday - 1; // tm_wday: 0=domingo..6=sábado -> seg=0..sex=4
  if (idxDia < 0 || idxDia > 4) return;
  if (!agenda.diasAtivos[idxDia]) return;

  char hhmm[6];
  snprintf(hhmm, sizeof(hhmm), "%02d:%02d", t.tm_hour, t.tm_min);
  char chave[24];
  snprintf(chave, sizeof(chave), "%d-%d|%s", t.tm_year, t.tm_yday, hhmm);
  if (agendaUltimoDisparo == String(chave)) return;

  if (String(hhmm) == agenda.horaLigar) {
    agendaUltimoDisparo = chave;
    ligado = true;
    temperatura = agenda.tempLigar;
    aplicarEstado();
    Serial.println("[Agenda] Ligou automaticamente");
  } else if (String(hhmm) == agenda.horaDesligar) {
    agendaUltimoDisparo = chave;
    ligado = false;
    aplicarEstado();
    Serial.println("[Agenda] Desligou automaticamente");
  }
}

// ===================== MENU DE TESTE DE PROTOCOLO (via Monitor Serial) =====================
void menuSerial() {
  if (!Serial.available()) return;
  String linha = Serial.readStringUntil('\n');
  linha.trim();
  int opc = linha.toInt();

  decode_type_t protocolos[] = {
    decode_type_t::COOLIX, decode_type_t::MIDEA, decode_type_t::GREE,
    decode_type_t::ELECTRA_AC, decode_type_t::FUJITSU_AC,
    decode_type_t::HITACHI_AC1, decode_type_t::TCL112AC
  };
  const char* nomes[] = { "COOLIX", "MIDEA", "GREE", "ELECTRA_AC", "FUJITSU_AC", "HITACHI_AC1", "TCL112AC" };

  if (opc >= 1 && opc <= 7) {
    acProtocol = protocolos[opc - 1];
    Serial.printf("Testando %s: ligando em 22C...\n", nomes[opc - 1]);
    enviarComandoAc(true, 22, acProtocol);
  } else if (opc == 0) {
    Serial.println("Enviando DESLIGAR no protocolo atual...");
    enviarComandoAc(false, temperatura, acProtocol);
  } else {
    Serial.println("1=COOLIX 2=MIDEA 3=GREE 4=ELECTRA_AC 5=FUJITSU_AC 6=HITACHI_AC1 7=TCL112AC  0=desligar");
  }
}

// ===================== SETUP / LOOP =====================
unsigned long ultimaChecagemAgenda = 0;

void setup() {
  Serial.begin(115200);
  delay(500);

  carregarAgenda();

  WiFiManager wm;
  bool ok = wm.autoConnect(WIFI_PORTAL_SSID, WIFI_PORTAL_SENHA);
  if (!ok) {
    Serial.println("Não conectou ao WiFi, reiniciando...");
    ESP.restart();
  }

  Serial.println();
  Serial.print("Conectado! IP deste ESP: ");
  Serial.println(WiFi.localIP());
  Serial.println("-> Cole esse IP no campo de IP da sala, no painel admin do app.");

  configTime(-3 * 3600, 0, "a.st1.ntp.br", "pool.ntp.org");

  String base = "/sala/" + String(SALA_ID);
  server.on((base + "/estado").c_str(), HTTP_GET, handleEstado);
  server.on((base + "/estado").c_str(), HTTP_OPTIONS, handlePreflight);
  server.on((base + "/ligar").c_str(), HTTP_POST, handleLigar);
  server.on((base + "/ligar").c_str(), HTTP_OPTIONS, handlePreflight);
  server.on((base + "/desligar").c_str(), HTTP_POST, handleDesligar);
  server.on((base + "/desligar").c_str(), HTTP_OPTIONS, handlePreflight);
  server.on((base + "/temperatura").c_str(), HTTP_POST, handleTemperatura);
  server.on((base + "/temperatura").c_str(), HTTP_OPTIONS, handlePreflight);

  server.on("/admin/login", HTTP_POST, handleLogin);
  server.on("/admin/login", HTTP_OPTIONS, handlePreflight);
  server.on("/admin/agenda", HTTP_GET, handleGetAgenda);
  server.on("/admin/agenda", HTTP_POST, handleSetAgenda);
  server.on("/admin/agenda", HTTP_OPTIONS, handlePreflight);
  server.on("/wifi/reset", HTTP_GET, handleWifiReset);

  server.begin();

  Serial.println("Servidor HTTP pronto na porta 80.");
  Serial.println("Menu de teste IR: 1=COOLIX 2=MIDEA 3=GREE 4=ELECTRA_AC 5=FUJITSU_AC 6=HITACHI_AC1 7=TCL112AC  0=desligar");
}

void loop() {
  server.handleClient();
  menuSerial();

  if (millis() - ultimaChecagemAgenda > 20000) {
    ultimaChecagemAgenda = millis();
    checarAgenda();
  }
}
