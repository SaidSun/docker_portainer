#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <math.h>
#include <stdlib.h>
#include "config.h"
#include "cooling_controller.h"

#if !defined(WIFI_SSID) || !defined(WIFI_PASSWORD) || !defined(DHT_PIN) || !defined(DHT_SENSOR_TYPE)
#error "Configure Wi-Fi and DHT in config.h; see config.example.h"
#endif
#ifndef VM_QUERY_HOST
#define VM_QUERY_HOST ""
#endif
#ifndef VM_QUERY_PORT
#define VM_QUERY_PORT 8429
#endif
#ifndef FAN_PWM_PIN
#define FAN_PWM_PIN D5
#endif
#ifndef FAN_PWM_DIRECT
#define FAN_PWM_DIRECT 0
#endif
#if FAN_PWM_DIRECT != 0 && FAN_PWM_DIRECT != 1
#error "FAN_PWM_DIRECT must be 0 (transistor) or 1 (direct open drain)"
#endif
#ifndef FAN_TACH_PIN
#define FAN_TACH_PIN D6
#endif
#ifndef FAN_TACH_PULSES_PER_REV
#define FAN_TACH_PULSES_PER_REV 2
#endif
static_assert(FAN_TACH_PULSES_PER_REV > 0, "FAN_TACH_PULSES_PER_REV must be positive");

namespace {
constexpr uint32_t SENSOR_INTERVAL_MS = 2500;
constexpr uint32_t WIFI_RETRY_MS = 30000;
constexpr uint32_t TACH_SAMPLE_MS = 5000;
constexpr uint32_t VM_POLL_MS = 20000;
constexpr char CONTENT_TYPE[] = "text/plain; version=0.0.4";
// Both the exporter result and the scrape must be recent and successful.
constexpr char DISK_QUERY[] =
  "disk_control_max_temperature_celsius{job=\"disk-control\"} "
  "and on(job,instance) (disk_control_read_success{job=\"disk-control\"} == 1) "
  "and on(job,instance) (up{job=\"disk-control\"} == 1) "
  "and on(job,instance) (lag(disk_control_max_temperature_celsius{job=\"disk-control\"}[60s]) <= 45) "
  "and on(job,instance) (lag(disk_control_read_success{job=\"disk-control\"}[60s]) <= 45) "
  "and on(job,instance) (lag(up{job=\"disk-control\"}[60s]) <= 45)";
ESP8266WebServer server(80);
DHT dht(DHT_PIN, DHT_SENSOR_TYPE);
cooling::Controller controller;
volatile uint32_t tachPulses = 0;
uint32_t lastSensorAt = 0, lastWifiRetryAt = 0, lastHddAt = 0;
uint32_t lastTachSampleAt = 0, lastTachPulseAt = 0;
uint32_t lastVmPollAt = 0;
bool sensorValid = false, hddReceived = false, tachAvailable = false;
bool tachFault = false, announcedWifi = false;
bool vmPolled = false;
float airCelsius = NAN, humidityRatio = NAN, hddCelsius = NAN, rpm = NAN;
int appliedDuty = -1;

void IRAM_ATTR onTachPulse() { ++tachPulses; }

bool validHdd() {
  return hddReceived && millis() - lastHddAt <= cooling::HDD_TIMEOUT_MS;
}

void startWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print(F("Connecting to Wi-Fi: "));
  Serial.println(WIFI_SSID);
}

void updateWifi(uint32_t now) {
  if (WiFi.status() == WL_CONNECTED) {
    if (!announcedWifi) {
      Serial.println(F("WiFi connected"));
      Serial.print(F("IP address: ")); Serial.println(WiFi.localIP());
      Serial.print(F("Metrics endpoint: http://")); Serial.print(WiFi.localIP());
      Serial.println(F("/metrics"));
      announcedWifi = true;
    }
  } else {
    if (announcedWifi) Serial.println(F("Wi-Fi connection lost; fan failsafe active"));
    announcedWifi = false;
    if (now - lastWifiRetryAt >= WIFI_RETRY_MS) {
      Serial.println(F("Wi-Fi reconnecting..."));
      WiFi.reconnect();
      lastWifiRetryAt = now;
    }
  }
}

void updateDht(uint32_t now) {
  if (lastSensorAt && now - lastSensorAt < SENSOR_INTERVAL_MS) return;
  lastSensorAt = now;
  const float humidity = dht.readHumidity();
  const float temperature = dht.readTemperature();
  sensorValid = isfinite(humidity) && isfinite(temperature) && humidity >= 0 &&
                humidity <= 100 && temperature >= -20 && temperature <= 80;
  if (!sensorValid) {
    Serial.println(F("DHT read failed; fan failsafe active"));
    return;
  }
  airCelsius = temperature;
  humidityRatio = humidity / 100.0f;
  Serial.printf("Sensor: %.2f C, %.2f %% RH\n", temperature, humidity);
}

void updateTach(uint32_t now) {
  if (now - lastTachSampleAt < TACH_SAMPLE_MS) return;
  const uint32_t elapsed = now - lastTachSampleAt;
  noInterrupts();
  const uint32_t pulses = tachPulses;
  tachPulses = 0;
  interrupts();
  lastTachSampleAt = now;
  if (pulses) {
    lastTachPulseAt = now;
    rpm = (float)pulses * 60000.0f / (elapsed * FAN_TACH_PULSES_PER_REV);
    tachAvailable = true;
  } else {
    tachAvailable = false;
    rpm = NAN;
  }
  tachFault = now - lastTachPulseAt >= cooling::TACH_TIMEOUT_MS;
}

void applyFan() {
  const int duty = constrain((int)roundf(controller.duty), 0, 100);
  if (duty == appliedDuty) return;
#if FAN_PWM_DIRECT
  // Open drain HIGH releases the line: no external transistor inversion.
  analogWriteMode(FAN_PWM_PIN, duty * 255 / 100, true);
#else
  // External transistor inverts GPIO; pull its base/gate down during reset.
  const int inverted = (100 - duty) * 255 / 100;
  analogWrite(FAN_PWM_PIN, inverted);
#endif
  appliedDuty = duty;
}

void appendGauge(String& out, const char* name, const char* help, float value, bool available = true) {
  out += F("# HELP "); out += name; out += ' '; out += help; out += '\n';
  out += F("# TYPE "); out += name; out += F(" gauge\n");
  if (available && isfinite(value)) { out += name; out += ' '; out += String(value, 3); out += '\n'; }
}

void metrics() {
  String out; out.reserve(2300);
  appendGauge(out, "esp8266_temperature_celsius", "Air temperature in Celsius.", airCelsius, sensorValid);
  appendGauge(out, "esp8266_humidity_ratio", "Relative humidity ratio.", humidityRatio, sensorValid);
  appendGauge(out, "esp8266_sensor_read_success", "Latest DHT read succeeded.", sensorValid ? 1 : 0);
  appendGauge(out, "esp8266_hdd_control_temperature_celsius", "Hottest selected HDD temperature.", hddCelsius, validHdd());
  appendGauge(out, "esp8266_hdd_temperature_data_valid", "Fresh complete HDD temperatures received.", validHdd() ? 1 : 0);
  appendGauge(out, "esp8266_hdd_temperature_rise_celsius", "Hottest HDD temperature rise over approximately five minutes.", controller.riseCelsius);
  appendGauge(out, "esp8266_fan_pwm_ratio", "Commanded fan PWM duty ratio.", controller.duty / 100.0f);
  appendGauge(out, "esp8266_fan_hdd_demand_ratio", "Fan demand based on HDD temperature.", controller.hddDemand / 100.0f);
  appendGauge(out, "esp8266_fan_air_demand_ratio", "Fan demand based on air temperature.", controller.airDemand / 100.0f);
  appendGauge(out, "esp8266_fan_fast_heating", "Fast HDD heating boost is active.", controller.boost ? 1 : 0);
  appendGauge(out, "esp8266_fan_speed_rpm", "Measured fan speed in RPM.", rpm, tachAvailable);
  appendGauge(out, "esp8266_fan_tach_available", "Tachometer pulses detected in the last sampling window.", tachAvailable ? 1 : 0);
  appendGauge(out, "esp8266_fan_tach_fault", "Fan tachometer timeout detected.", tachFault ? 1 : 0);
  appendGauge(out, "esp8266_fan_failsafe_active", "Fan failsafe is active.", controller.failsafe ? 1 : 0);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, CONTENT_TYPE, out);
}

String urlEncode(const char* input) {
  static const char hex[] = "0123456789ABCDEF";
  String result;
  result.reserve(strlen(input) * 2);
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(input); *p; ++p) {
    const unsigned char c = *p;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      result += static_cast<char>(c);
    } else {
      result += '%'; result += hex[c >> 4]; result += hex[c & 15];
    }
  }
  return result;
}

bool fetchVictoriaTemperature(float& temperature) {
  if (!strlen(VM_QUERY_HOST) || !strcmp(VM_QUERY_HOST, "127.0.0.1") || !strcmp(VM_QUERY_HOST, "0.0.0.0")) {
    Serial.println(F("Set VM_QUERY_HOST to the Linux host LAN address"));
    return false;
  }
  WiFiClient client;
  client.setTimeout(2000);
  HTTPClient http;
  http.setTimeout(2000);
  const String path = String(F("/api/v1/query?query=")) + urlEncode(DISK_QUERY);
  if (!http.begin(client, VM_QUERY_HOST, VM_QUERY_PORT, path)) return false;
  const int status = http.GET();
  if (status != HTTP_CODE_OK || http.getSize() > 4096) {
    Serial.printf("VictoriaMetrics query failed: HTTP %d\n", status);
    http.end();
    return false;
  }
  const String body = http.getString();
  http.end();
  if (body.length() > 4096) return false;
  DynamicJsonDocument doc(3072);
  if (deserializeJson(doc, body) || doc["status"] != "success" || doc["data"]["resultType"] != "vector") return false;
  JsonArray results = doc["data"]["result"].as<JsonArray>();
  if (results.isNull() || results.size() != 1) return false;
  const char* text = results[0]["value"][1];
  if (!text) return false;
  char* end = nullptr;
  const float value = strtof(text, &end);
  if (end == text || *end != '\0' || !isfinite(value) || value < 0 || value > 85) return false;
  temperature = value;
  return true;
}

void updateVictoria(uint32_t now) {
  if (WiFi.status() != WL_CONNECTED) {
    if (hddReceived) controller.invalidateHdd();
    hddReceived = false;
    vmPolled = false;
    return;
  }
  if (vmPolled && now - lastVmPollAt < VM_POLL_MS) return;
  vmPolled = true;
  lastVmPollAt = now;
  float value;
  if (!fetchVictoriaTemperature(value)) {
    hddReceived = false;
    controller.invalidateHdd();
    Serial.println(F("VictoriaMetrics disk data unavailable; fan failsafe active"));
    return;
  }
  hddCelsius = value;
  lastHddAt = millis();
  hddReceived = true;
  controller.recordHdd(value, lastHddAt);
  Serial.printf("VictoriaMetrics hottest disk: %.2f C\n", value);
}
}  // namespace

void setup() {
  // Release the fan PWM input before initializing Wi-Fi and DHT.
#if FAN_PWM_DIRECT
  // Set the latch before enabling open drain so it never actively drives HIGH.
  digitalWrite(FAN_PWM_PIN, HIGH);
  pinMode(FAN_PWM_PIN, OUTPUT_OPEN_DRAIN);
#else
  pinMode(FAN_PWM_PIN, OUTPUT);
  digitalWrite(FAN_PWM_PIN, LOW);
#endif
  analogWriteRange(255);
  analogWriteFreq(25000);
  pinMode(FAN_TACH_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(FAN_TACH_PIN), onTachPulse, FALLING);
  Serial.begin(115200);
  Serial.println();
  Serial.println(F("ESP8266 HDD cooling controller and Prometheus exporter"));
#if FAN_PWM_DIRECT
  Serial.println(F("Fan PWM mode: direct open drain"));
#else
  Serial.println(F("Fan PWM mode: external transistor"));
#endif
  dht.begin();
  startWifi();
  server.on("/", HTTP_GET, metrics);
  server.on("/metrics", HTTP_GET, metrics);
  server.onNotFound([]() { server.send(404, "text/plain", "Not found\n"); });
  server.begin();
  Serial.println(F("HTTP server started"));
}

void loop() {
  const uint32_t now = millis();
  updateWifi(now);
  updateDht(now);
  updateTach(now);
  controller.update(now, hddCelsius, airCelsius, validHdd(), sensorValid,
                    WiFi.status() == WL_CONNECTED, tachFault);
  applyFan();
  server.handleClient();
  updateVictoria(now);
  controller.update(millis(), hddCelsius, airCelsius, validHdd(), sensorValid,
                    WiFi.status() == WL_CONNECTED, tachFault);
  applyFan();
  yield();
}
