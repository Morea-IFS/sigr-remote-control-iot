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

const uint16_t kIrLed = 12; 
const uint16_t kRecvPin = 14;
const uint16_t kCaptureBufferSize = 2048;
const uint8_t kTimeout = 50;

IRsend irsend(kIrLed);
IRrecv irrecv(kRecvPin, kCaptureBufferSize, kTimeout, true);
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
void sendCodeToDjango(String protocol, String valueStr, uint16_t bits);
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

      if (results.decode_type != UNKNOWN && !results.overflow) {
        if (results.bits > 10) {
            String val = uint64ToString(results.value);
            Serial.printf("Valor Hex: %s\n", resultToHexidecimal(&results).c_str());
            Serial.printf("Valor Dec: %s\n", val.c_str());
            
            sendCodeToDjango(typeToString(results.decode_type), val, results.bits);
            learningMode = false;
        } else {
            Serial.println("Sinal muito curto (ruido), ignorando.");
        }
      } else if (results.overflow) {
          Serial.println("Buffer estourou! Sinal muito longo para o buffer atual.");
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

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nConectado! IP: " + WiFi.localIP().toString());
  } else {
    Serial.println("\nFalha na conexao WiFi!");
  }
}

bool authenticateDevice() {
  String path = String(SERVER_URL) + "/api/authenticate/";
  String macAddress = WiFi.macAddress();
  
  JsonDocument doc;
  doc["macAddress"] = macAddress;
  doc["deviceIp"] = WiFi.localIP().toString();

  String serializedData;
  serializeJson(doc, serializedData);

  if (http.begin(client, path)) {
    http.addHeader("Content-Type", "application/json");
    int httpResponseCode = http.POST(serializedData);
    
    if (httpResponseCode == HTTP_CODE_OK) {
      String payload = http.getString();
      doc.clear();
      DeserializationError error = deserializeJson(doc, payload);
      
      if (error) {
        Serial.println("Erro ao desserializar JSON de autenticacao");
        http.end();
        return false;
      }
      
      deviceConfig.deviceId = doc["id"].as<String>();
      deviceConfig.deviceName = doc["deviceName"].as<String>();
      deviceConfig.apiToken = doc["api_token"].as<String>();
      deviceConfig.isAuthenticated = true;
      
      Serial.println("Autenticado com sucesso!");
      Serial.println("Device: " + deviceConfig.deviceName);
      
      http.end();
      return true;
    } else {
      Serial.println("Falha ao autenticar. Codigo: " + String(httpResponseCode));
      http.end();
      return false;
    }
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
  
  if (server.method() != HTTP_POST) { 
    server.send(405, "text/plain", "Method Not Allowed"); 
    return; 
  }

  String body = server.arg("plain");
  JsonDocument doc;
  deserializeJson(doc, body);

  String protocolStr = doc["protocol"];
  String valueStr = doc["value"];
  uint16_t bits = doc["bits"];
  
  Serial.printf("EMITIR: %s, Valor: %s, Bits: %d\n", protocolStr.c_str(), valueStr.c_str(), bits);

  uint64_t value = strtoull(valueStr.c_str(), NULL, 10);
  decode_type_t type = strToDecodeType(protocolStr.c_str());
  
  irsend.send(type, value, bits);
  delay(50);

  server.send(200, "application/json", "{\"status\":\"sent\", \"target\":\"" + protocolStr + "\"}");
}

void handleLearn() {
  if (!deviceConfig.isAuthenticated) { server.send(403, "text/plain", "Auth Error"); return; }

  targetRemoteId = server.arg("remote_id").toInt();
  targetBtnName = server.arg("btn_name");
  targetKeyName = server.arg("key_name");
  
  learningMode = true;
  irrecv.resume(); 
  Serial.println("Modo Aprendizado ATIVADO via requisicao Web");
  server.send(200, "application/json", "{\"status\":\"listening_mode_active\"}");
}

void sendCodeToDjango(String protocol, String valueStr, uint16_t bits) {
  String path = String(SERVER_URL) + "/remote/api/callback/save/";
  
  JsonDocument doc;
  doc["remote_id"] = targetRemoteId;
  doc["btn_name"] = targetBtnName;
  doc["key_name"] = targetKeyName;
  doc["protocol"] = protocol;
  doc["value"] = valueStr;
  doc["bits"] = bits;

  String payload;
  serializeJson(doc, payload);

  Serial.println("Enviando para Django: " + payload);

  if (http.begin(client, path)) {
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", "Token " + deviceConfig.apiToken); 

    int httpCode = http.POST(payload);
    Serial.printf("Resposta Django: %d\n", httpCode);
    if (httpCode > 0) {
        String response = http.getString();
        Serial.println("Body Django: " + response);
    }
    http.end();
  } else {
    Serial.println("Falha na conexao com Django");
  }
}