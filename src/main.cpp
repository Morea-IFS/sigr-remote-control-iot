#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h> 
#include <ESP8266HTTPClient.h>
#include <WiFiClient.h>
#include <IRremoteESP8266.h>
#include <IRrecv.h>
#include <IRsend.h>
#include <IRutils.h>
#include <ArduinoJson.h>

const char* SSID = "";
const char* PASSWORD = "";
const char* SERVER_URL = ""; 

const uint16_t IrLed = 4; 
const uint16_t RecvPin = 2;
const uint16_t CaptureBufferSize = 2048;
const uint8_t Timeout = 50;

IRsend irsend(IrLed);
IRrecv irrecv(RecvPin, CaptureBufferSize, Timeout, true);
decode_results results;
ESP8266WebServer server(80);
WiFiClient client;
HTTPClient http;

struct DeviceConfig {
  String apiToken;
  String deviceId;
  String deviceName;
  bool isAuthenticated = false;
};

DeviceConfig deviceConfig;
bool learningMode = false;
int targetRemoteId = 0;
String targetBtnName = "";
String targetKeyName = "";

void connectToWiFi();
bool authenticateDevice();
void sendCodeToDjango(JsonDocument &doc);
void handleEmit();
void handleLearn();
void handleRoot();

void setup() {
  Serial.begin(115200);
  
  irsend.begin();
  irrecv.enableIRIn();
  
  connectToWiFi();
  while (!authenticateDevice()) {
    Serial.println("Falha na autenticacao... Tentando novamente em 5s");
    delay(5000);
  }

  server.on("/", handleRoot);
  server.on("/emit", HTTP_POST, handleEmit);
  server.on("/learn", HTTP_GET, handleLearn);
  server.begin();
  Serial.println("Servidor HTTP iniciado no ESP.");
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    connectToWiFi();
    authenticateDevice();
  }

  server.handleClient();

  if (learningMode) {
    if (irrecv.decode(&results)) {
      Serial.println("Sinal detectado!");
      Serial.printf("Protocolo: %s, Bits: %d, Overflow: %s\n", 
                    typeToString(results.decode_type).c_str(), 
                    results.bits, 
                    results.overflow ? "SIM" : "NAO");

      if (!results.overflow) {
        JsonDocument doc;

        doc["remote_id"] = targetRemoteId;
        doc["btn_name"] = targetBtnName;
        doc["key_name"] = targetKeyName;
        doc["protocol"] = typeToString(results.decode_type);

        if (results.decode_type != UNKNOWN && results.bits <= 64) {
          String val = uint64ToString(results.value);
          Serial.printf("Valor HEX: %s\n", resultToHexidecimal(&results).c_str());
          Serial.printf("Valor DEC: %s\n", val.c_str());

          doc["type"] = "simple";
          doc["value"] = val;
          doc["bits"] = results.bits;

        } else {
          Serial.println("Salvando como RAW");

          doc["type"] = "raw";

          JsonArray raw = doc["raw"].to<JsonArray>();
          for (uint16_t i = 1; i < results.rawlen; i++) {
            raw.add(results.rawbuf[i] * kRawTick); 
          }
        }

        sendCodeToDjango(doc);
        learningMode = false;
      } else {
        Serial.println("Buffer estourou!");
      }

      irrecv.resume();
    }
  }
}

void connectToWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;

  Serial.println("Conectando ao WiFi...");
  WiFi.begin(SSID, PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println("\nConectado! IP: " + WiFi.localIP().toString());
}

bool authenticateDevice() {
  String path = String(SERVER_URL) + "/api/authenticate/";
  
  JsonDocument doc;
  doc["macAddress"] = WiFi.macAddress();
  doc["deviceIp"] = WiFi.localIP().toString();

  String serializedData;
  serializeJson(doc, serializedData);

  if (http.begin(client, path)) {
    http.addHeader("Content-Type", "application/json");
    int httpResponseCode = http.POST(serializedData);
    
    if (httpResponseCode == HTTP_CODE_OK) {
      String payload = http.getString();
      deserializeJson(doc, payload);

      deviceConfig.deviceId = doc["id"].as<String>();
      deviceConfig.deviceName = doc["deviceName"].as<String>();
      deviceConfig.apiToken = doc["api_token"].as<String>();
      deviceConfig.isAuthenticated = true;

      Serial.println("Autenticado com sucesso!");
      http.end();
      return true;
    }
    http.end();
  }
  return false;
}

void handleRoot() {
  server.send(200, "text/plain", "IR Device Online: " + deviceConfig.deviceName);
}

void handleEmit() {
  if (!deviceConfig.isAuthenticated) { 
    server.send(403, "application/json", "{\"error\":\"Device not authenticated\"}"); 
    return; 
  }

  String body = server.arg("plain");
  JsonDocument doc;
  deserializeJson(doc, body);

  String typeField = doc["type"] | "simple";
  String protocolStr = doc["protocol"];

  Serial.println("Recebido comando IR");

  if (typeField == "simple") {
    uint64_t value = strtoull(doc["value"], NULL, 10);
    uint16_t bits = doc["bits"];
    decode_type_t type = strToDecodeType(protocolStr.c_str());

    irsend.send(type, value, bits);
  } 
  else if (typeField == "raw") {
    JsonArray arr = doc["raw"];
    uint16_t rawData[arr.size()];

    for (int i = 0; i<arr.size(); i++) {
      rawData[i] = arr[i];
    }

    irsend.sendRaw(rawData, arr.size(), 38);
  }

  server.send(200, "application/json", "{\"status\":\"sent\"}");
}

void handleLearn() {
  if (!deviceConfig.isAuthenticated) { 
    server.send(403, "text/plain", "Auth Error"); 
    return; 
  }

  targetRemoteId = server.arg("remote_id").toInt();
  targetBtnName = server.arg("btn_name");
  targetKeyName = server.arg("key_name");
  
  learningMode = true;
  irrecv.resume(); 

  Serial.println("Modo Aprendizado ATIVADO");
  server.send(200, "application/json", "{\"status\":\"listening_mode_active\"}");
}

void sendCodeToDjango(JsonDocument &doc) {
  String path = String(SERVER_URL) + "/remote/api/callback/save/";

  String payload;
  serializeJson(doc, payload);

  Serial.println("Enviando: " + payload);

  if (http.begin(client, path)) {
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", "Token " + deviceConfig.apiToken);

    int httpCode = http.POST(payload);
    Serial.printf("Resposta: %d\n", httpCode);

    if (httpCode > 0) {
      Serial.println(http.getString());
    }

    http.end();
  }
}