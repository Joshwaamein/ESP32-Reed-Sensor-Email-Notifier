#include <Arduino.h>
#include <WiFi.h>
#include <ESP_Mail_Client.h>
#include <ESP_Mail_Recovery.h>
#include <time.h>
#include <atomic>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <esp_wifi.h>
#include "door_state.h"
#include "status_http.h"
#include "secrets.h"

#if ESP_MAIL_RECOVERY_PATCH_LEVEL != 1
#error Apply the checked ESP Mail Client recovery patch before compiling.
#endif

SET_LOOP_TASK_STACK_SIZE(16384);

//======================================================================
// USER CONFIGURATION
//======================================================================

// --- Wi-Fi Networks ---
struct WifiCredential {
  const char* ssid;
  const char* password;
};

WifiCredential credentials[] = {
  {PRIMARY_WIFI_SSID, PRIMARY_WIFI_PASSWORD},
  {FALLBACK_WIFI_SSID, FALLBACK_WIFI_PASSWORD}
};

constexpr unsigned long WIFI_ATTEMPT_TIMEOUT_MS = 15000;
constexpr unsigned long PRIMARY_RETRY_INTERVAL_MS = 5UL * 60UL * 1000UL;
constexpr unsigned long EMAIL_RETRY_INTERVAL_MS = 30UL * 1000UL;
constexpr unsigned long WIFI_RETRY_INTERVAL_MS = 10UL * 1000UL;
constexpr unsigned long HEALTH_INTERVAL_MS = 60UL * 1000UL;
constexpr size_t EVENT_QUEUE_LENGTH = 32;
constexpr uint16_t STATUS_PORT = 80;
constexpr unsigned long STATUS_REQUEST_TIMEOUT_MS = 2000;
constexpr uint32_t STATUS_TASK_STACK_BYTES = 8192;
constexpr unsigned long STATUS_LOST_AFTER_MS = 2000;
constexpr unsigned long STATUS_DRAIN_TIMEOUT_MS = 100;
constexpr size_t STATUS_DRAIN_MAX_BYTES = 1024;

#define FIRMWARE_REVISION "recovery revision 5"

// --- Pin Definitions ---
#define REED_PIN 23
#define LED_PIN 2 // Built-in LED on most ESP32 boards

// --- SMTP Server (Brevo / Sendinblue) ---
#define SMTP_HOST "smtp-relay.brevo.com"
#define SMTP_PORT 587


//======================================================================
// GLOBAL OBJECTS & VARIABLES
//======================================================================

QueueHandle_t eventQueue = nullptr;
TaskHandle_t sensorTaskHandle = nullptr;
SMTPSession smtp;
ESP_Mail_Session mailSession;
std::atomic<bool> doorOpen{true};
std::atomic<uint32_t> droppedEvents{0};
unsigned long lastPrimaryRetryTime = 0;
unsigned long lastHealthTime = 0;
RetryGate emailRetry(EMAIL_RETRY_INTERVAL_MS);
RetryGate wifiRetry(WIFI_RETRY_INTERVAL_MS);

// Read-only status page. A small backlog is enough for a single poller.
WiFiServer statusServer(STATUS_PORT, 2);
TaskHandle_t statusTaskHandle = nullptr;
std::atomic<uint32_t> doorChanges{0};
std::atomic<uint32_t> lastChangeMs{0};
std::atomic<uint32_t> lastChangeUtc{0};
std::atomic<uint32_t> emailsAccepted{0};
std::atomic<uint32_t> emailFailures{0};
std::atomic<uint32_t> lastEmailOkUtc{0};
std::atomic<uint32_t> lastEmailFailUtc{0};
std::atomic<uint32_t> wifiAssociations{0};

// Function prototypes
void smtpCallback(SMTP_Status status);
bool connectToWiFi();
bool connectToNetwork(const WifiCredential& credential);
void reconnectToPrimaryIfDue();
void syncTime();
bool sendEmailNotification(const DoorEvent& event);
void monitorSensor(void* argument);
void printHealth();
uint32_t utcNow();
bool readAccessPoint(wifi_ap_record_t& accessPoint);
bool isPrimaryNetwork(const wifi_ap_record_t& accessPoint);
void serveStatus(void* argument);
void answerStatusRequest(WiFiClient& client);
void drainRequest(WiFiClient& client);
void replyWithStatus(WiFiClient& client);
void sendStatusResponse(WiFiClient& client, const char* statusLine,
                        const char* body, size_t bodyLength);

void setup() {
  Serial.begin(115200);
  Serial.println("\nESP32 Reed Switch Email Notifier (Brevo), " FIRMWARE_REVISION);
  Serial.printf("Reset reason: %d\n", static_cast<int>(esp_reset_reason()));

  pinMode(REED_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  doorOpen.store(digitalRead(REED_PIN) == HIGH);
  digitalWrite(LED_PIN, doorOpen.load() ? HIGH : LOW);
  Serial.print("Initial sensor state: ");
  Serial.println(doorOpen.load() ? "OPEN" : "CLOSED");
  eventQueue = xQueueCreate(EVENT_QUEUE_LENGTH, sizeof(DoorEvent));
  if (!eventQueue || xTaskCreatePinnedToCore(monitorSensor, "door-sensor", 4096,
      nullptr, 2, &sensorTaskHandle, 1) != pdPASS) {
    Serial.println("FATAL: sensor queue/task allocation failed; restarting.");
    delay(1000);
    ESP.restart();
  }
  smtp.debug(1);
  smtp.callback(smtpCallback);
  smtp.setTCPTimeout(10);
  // Alerting matters more than the page, so a failed start is not fatal.
  // Same core as the sensor task and a lower priority: replyWithStatus relies
  // on both to read the door fields as one consistent set.
  if (xTaskCreatePinnedToCore(serveStatus, "status-http", STATUS_TASK_STACK_BYTES,
      nullptr, 1, &statusTaskHandle, 1) != pdPASS) {
    statusTaskHandle = nullptr;
    Serial.println("WARNING: status page task allocation failed; continuing without it.");
  }
}

void monitorSensor(void* argument) {
  DoorMonitor monitor(doorOpen.load(), millis());
  for (;;) {
    uint32_t now = millis();
    if (monitor.update(digitalRead(REED_PIN) == HIGH, now)) {
      bool open = monitor.isOpen();
      time_t utc = time(nullptr);
      DoorEvent event{now,
                      utc >= 1000000000 ? static_cast<uint32_t>(utc) : 0, open};
      // Stored back to back, with no call that can wait in between, so the
      // lower-priority status task never reads a half-updated set.
      doorOpen.store(open);
      lastChangeMs.store(event.observedAtMs);
      lastChangeUtc.store(event.observedAtUtc);
      doorChanges.fetch_add(1);
      digitalWrite(LED_PIN, open ? HIGH : LOW);
      if (xQueueSend(eventQueue, &event, 0) != pdTRUE) {
        droppedEvents.fetch_add(1);
      }
    }
    // This task owns the LED and never waits for Wi-Fi or SMTP.
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void loop() {
  printHealth();
  if (WiFi.status() != WL_CONNECTED && wifiRetry.ready(millis())) {
    Serial.println("WiFi disconnected. Attempting to reconnect...");
    if (connectToWiFi()) {
      wifiRetry.succeeded();
      syncTime();
    } else {
      wifiRetry.failed(millis());
      Serial.println("WiFi unavailable; queued events retained; retry in 10 seconds.");
    }
  }

  DoorEvent event;
  if (WiFi.status() == WL_CONNECTED && emailRetry.ready(millis()) &&
      xQueuePeek(eventQueue, &event, 0) == pdTRUE) {
    if (sendEmailNotification(event)) {
      xQueueReceive(eventQueue, &event, 0);
      emailRetry.succeeded();
      emailsAccepted.fetch_add(1);
      lastEmailOkUtc.store(utcNow());
    } else {
      // Pace retries from completion, including a slow failed attempt.
      emailRetry.failed(millis());
      emailFailures.fetch_add(1);
      lastEmailFailUtc.store(utcNow());
      Serial.println("Alert retained; retry in 30 seconds.");
    }
  }

  reconnectToPrimaryIfDue();
  delay(10);
}

void printHealth() {
  static uint32_t reportedDrops = 0;
  uint32_t drops = droppedEvents.load();
  if (drops != reportedDrops) {
    Serial.printf("WARNING: event queue full; %lu new transitions dropped this boot.\n",
                  static_cast<unsigned long>(drops));
    reportedDrops = drops;
  }
  if (millis() - lastHealthTime < HEALTH_INTERVAL_MS) return;
  lastHealthTime = millis();
  Serial.printf("Health: uptime=%lus door=%s wifi=%d queued=%u dropped=%lu heap=%u min_heap=%u sensor_stack=%u\n",
                millis() / 1000, doorOpen.load() ? "OPEN" : "CLOSED", WiFi.status(),
                static_cast<unsigned>(uxQueueMessagesWaiting(eventQueue)),
                static_cast<unsigned long>(drops), static_cast<unsigned>(ESP.getFreeHeap()),
                static_cast<unsigned>(ESP.getMinFreeHeap()),
                static_cast<unsigned>(uxTaskGetStackHighWaterMark(sensorTaskHandle)));
}

bool connectToNetwork(const WifiCredential& credential) {
  Serial.print("Trying to connect to SSID: ");
  Serial.println(credential.ssid);
  WiFi.begin(credential.ssid, credential.password);
  unsigned long startAttemptTime = millis();
  while (WiFi.status() != WL_CONNECTED &&
         millis() - startAttemptTime < WIFI_ATTEMPT_TIMEOUT_MS) {
    Serial.print(".");
    delay(500);
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\nFailed to connect.");
    WiFi.disconnect(true);
    delay(100);
    return false;
  }

  // Tells the status task to listen afresh on the rebuilt network interface.
  wifiAssociations.fetch_add(1);
  Serial.println("\nConnected!");
  Serial.print("SSID: ");
  Serial.println(WiFi.SSID());
  Serial.print("IP Address: ");
  Serial.println(WiFi.localIP());
  return true;
}

bool connectToWiFi() {
  Serial.println("Connecting to WiFi...");
  WiFi.mode(WIFI_STA);
  const size_t numNetworks = sizeof(credentials) / sizeof(credentials[0]);
  for (size_t i = 0; i < numNetworks; i++) {
    if (connectToNetwork(credentials[i])) {
      lastPrimaryRetryTime = millis();
      return true;
    }
  }
  return false;
}

void reconnectToPrimaryIfDue() {
  if (WiFi.status() != WL_CONNECTED || WiFi.SSID() == PRIMARY_WIFI_SSID ||
      millis() - lastPrimaryRetryTime < PRIMARY_RETRY_INTERVAL_MS) {
    return;
  }

  lastPrimaryRetryTime = millis();
  Serial.println("Checking whether the primary WiFi network has returned...");
  WiFi.disconnect(true);
  delay(100);
  WiFi.mode(WIFI_STA);
  if (!connectToNetwork(credentials[0])) {
    Serial.println("Primary unavailable. Returning to the fallback network.");
    connectToNetwork(credentials[1]);
  }
}

void syncTime() {
  Serial.println("Syncing time via NTP...");
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");

  time_t now = time(nullptr);
  unsigned long startAttempt = millis();
  while (now < 1000000000UL && millis() - startAttempt < 15000) {
    delay(250);
    now = time(nullptr);
  }

  if (now < 1000000000UL) {
    Serial.println("WARNING: Failed to sync time via NTP. Email sending may fail.");
  } else {
    struct tm timeinfo;
    gmtime_r(&now, &timeinfo);
    Serial.print("Time synced: ");
    Serial.println(asctime(&timeinfo));
  }
}

bool sendEmailNotification(const DoorEvent& event) {
  const char* status = event.open ? "OPEN" : "CLOSED";
  Serial.printf("Sending %s alert, captured at uptime %lums, queued=%u\n", status,
                static_cast<unsigned long>(event.observedAtMs),
                static_cast<unsigned>(uxQueueMessagesWaiting(eventQueue)));

  // The library registers configuration pointers in the session. Keep both alive.
  ESP_Mail_Session& session = mailSession;
  session.server.host_name = SMTP_HOST;
  session.server.port = SMTP_PORT;
  session.login.email = AUTHOR_EMAIL;
  session.login.password = AUTHOR_PASSWORD;
  session.login.user_domain = "";
  session.secure.startTLS = true;

  // NTP time config for TLS certificate validation
  session.time.ntp_server = "pool.ntp.org";
  session.time.gmt_offset = 0;
  session.time.day_light_offset = 0;

  SMTP_Message message;
  message.sender.name = "ESP32 Door Sensor";
  message.sender.email = SENDER_EMAIL;
  // Keep the original subject identical across alerts for conversation grouping.
  message.subject = "Alert: Sensor Status Changed!";
  message.addRecipient("User", RECIPIENT_EMAIL);
  
  String htmlMsg = "<h2>Sensor Alert</h2><p>The sensor status changed to: <strong>" +
                   String(status) + "</strong></p>";
  if (event.observedAtUtc) {
    time_t captured = event.observedAtUtc;
    struct tm timeinfo;
    gmtime_r(&captured, &timeinfo);
    char timestamp[32];
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S UTC", &timeinfo);
    htmlMsg += "<p>Observed: " + String(timestamp) + "</p>";
  } else {
    htmlMsg += "<p>Observed before clock sync, uptime " + String(event.observedAtMs) + " ms.</p>";
  }
  if (droppedEvents.load()) {
    htmlMsg += "<p>Warning: queue overflow discarded " + String(droppedEvents.load()) +
               " newer transitions this boot.</p>";
  }
  message.html.content = htmlMsg.c_str();

  if (!smtp.connect(&session)) {
    Serial.printf("SMTP connect failed: %s (error=%d, reply=%d).\n",
                  smtp.errorReason().c_str(), smtp.errorCode(), smtp.statusCode());
    smtp.closeSession();
    return false;
  }

  // Submission acknowledgement, not QUIT delivery, decides whether to retry.
  if (!MailClient.sendMail(&smtp, &message, false)) {
    Serial.println("Error sending Email, " + smtp.errorReason());
    smtp.closeSession();
    return false;
  }
  if (!smtp.closeSession()) {
    Serial.println("SMTP close failed after message acceptance; event will not be resent.");
  }
  Serial.printf("%s alert accepted by SMTP server.\n", status);
  return true;
}

void smtpCallback(SMTP_Status status) {
  Serial.println(status.info());
  if (status.success()) {
    Serial.println("----------------");
  }
}

uint32_t utcNow() {
  time_t now = time(nullptr);
  return now >= 1000000000 ? static_cast<uint32_t>(now) : 0;
}

bool readAccessPoint(wifi_ap_record_t& accessPoint) {
  return WiFi.status() == WL_CONNECTED &&
         esp_wifi_sta_get_ap_info(&accessPoint) == ESP_OK;
}

bool isPrimaryNetwork(const wifi_ap_record_t& accessPoint) {
  return strcmp(reinterpret_cast<const char*>(accessPoint.ssid), PRIMARY_WIFI_SSID) == 0;
}

// Runs in its own task so the page answers while the main loop waits on Wi-Fi
// or SMTP. It only reads state; nothing here can change the device.
void serveStatus(void* argument) {
  uint32_t servedAssociation = 0;
  bool missing = false;
  uint32_t missingSinceMs = 0;
  for (;;) {
    // Rejoining Wi-Fi rebuilds the network interface under the listening socket,
    // so listen afresh after every association. The page is served only
    // while the device is on the primary profile.
    uint32_t association = wifiAssociations.load();
    wifi_ap_record_t accessPoint;
    bool wanted = readAccessPoint(accessPoint) && isPrimaryNetwork(accessPoint);
    // A roam can fail this read for a moment while the interface is intact, so
    // the listener closes only once the failure has lasted two seconds.
    if (wanted) {
      missing = false;
    } else if (!missing) {
      missing = true;
      missingSinceMs = millis();
    }
    bool lost = missing && millis() - missingSinceMs >= STATUS_LOST_AFTER_MS;
    if (statusServer && (lost || association != servedAssociation)) {
      statusServer.end();
    }
    if (statusServer && !wanted) {
      // Keep checking instead of serving, so a slow request cannot stretch the
      // gap between checks and the two seconds are of continuous failure.
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    if (!statusServer) {
      if (!wanted) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      statusServer.begin();
      if (!statusServer) {
        // A failed bind leaves its socket open. Close it, or each retry leaks
        // one and the mail client eventually cannot open a connection.
        statusServer.end();
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      servedAssociation = association;
    }
    WiFiClient client = statusServer.accept();
    if (!client) {
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    answerStatusRequest(client);
    drainRequest(client);
    client.stop();
  }
}

// Closing with unread request bytes sends a reset, which can make the client
// discard the reply it has just been sent. Bounded in bytes and time, so a
// client that keeps sending cannot hold this task; a request larger than the
// bound still ends in a reset.
void drainRequest(WiFiClient& client) {
  uint8_t scratch[64];
  size_t drained = 0;
  uint32_t started = millis();
  while (drained < STATUS_DRAIN_MAX_BYTES &&
         millis() - started < STATUS_DRAIN_TIMEOUT_MS && client.available() > 0) {
    int count = client.read(scratch, sizeof(scratch));
    if (count <= 0) return;
    drained += static_cast<size_t>(count);
  }
}

void answerStatusRequest(WiFiClient& client) {
  static const char badRequest[] = "{\"error\":\"bad request\"}\n";
  static const char notFound[] = "{\"error\":\"not found\"}\n";
  static const char badMethod[] = "{\"error\":\"method not allowed\"}\n";

  StatusRequestReader reader;
  StatusFeed state = StatusFeed::NeedMore;
  uint32_t started = millis();
  // One slow or silent client can hold this task for the timeout, never longer.
  while (state == StatusFeed::NeedMore && client.connected() &&
         millis() - started < STATUS_REQUEST_TIMEOUT_MS) {
    int value = client.read();
    if (value < 0) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    state = reader.feed(static_cast<char>(value));
  }
  if (state != StatusFeed::Complete) {
    sendStatusResponse(client, "400 Bad Request", badRequest, sizeof(badRequest) - 1);
    return;
  }

  switch (reader.route()) {
    case StatusRoute::Status:
      replyWithStatus(client);
      return;
    case StatusRoute::NotFound:
      sendStatusResponse(client, "404 Not Found", notFound, sizeof(notFound) - 1);
      return;
    case StatusRoute::BadMethod:
      sendStatusResponse(client, "405 Method Not Allowed", badMethod, sizeof(badMethod) - 1);
      return;
    case StatusRoute::BadRequest:
      sendStatusResponse(client, "400 Bad Request", badRequest, sizeof(badRequest) - 1);
      return;
  }
}

void replyWithStatus(WiFiClient& client) {
  static const char tooLarge[] = "{\"error\":\"status too large\"}\n";

  wifi_ap_record_t accessPoint;
  bool associated = readAccessPoint(accessPoint);
  // Report which profile is in use, not the network name.
  const char* profile = "none";
  if (associated) {
    profile = isPrimaryNetwork(accessPoint) ? "primary" : "fallback";
  }

  StatusSnapshot snapshot{};
  snapshot.firmware = FIRMWARE_REVISION;
  snapshot.wifiProfile = profile;
  snapshot.uptimeSeconds = millis() / 1000;
  snapshot.utc = utcNow();
  snapshot.resetReason = static_cast<int>(esp_reset_reason());
  // The sensor task can change these between two reads, so read them again if
  // the change count moved. It outranks this task on the same core, so its
  // update is never seen half done.
  uint32_t changes;
  do {
    changes = doorChanges.load();
    snapshot.doorOpen = doorOpen.load();
    snapshot.lastChangeUptimeMs = lastChangeMs.load();
    snapshot.lastChangeUtc = lastChangeUtc.load();
  } while (changes != doorChanges.load());
  snapshot.doorChanges = changes;
  snapshot.rssiDbm = associated ? accessPoint.rssi : 0;
  snapshot.queued = uxQueueMessagesWaiting(eventQueue);
  snapshot.dropped = droppedEvents.load();
  snapshot.emailsAccepted = emailsAccepted.load();
  snapshot.emailFailures = emailFailures.load();
  snapshot.lastEmailOkUtc = lastEmailOkUtc.load();
  snapshot.lastEmailFailUtc = lastEmailFailUtc.load();
  snapshot.heap = ESP.getFreeHeap();
  snapshot.minHeap = ESP.getMinFreeHeap();
  snapshot.sensorStack = uxTaskGetStackHighWaterMark(sensorTaskHandle);
  snapshot.statusStack = uxTaskGetStackHighWaterMark(nullptr);

  char body[STATUS_BODY_MAX_BYTES];
  int length = formatStatusJson(body, sizeof(body), snapshot);
  if (length < 0) {
    sendStatusResponse(client, "500 Internal Server Error", tooLarge, sizeof(tooLarge) - 1);
    return;
  }
  sendStatusResponse(client, "200 OK", body, static_cast<size_t>(length));
}

void sendStatusResponse(WiFiClient& client, const char* statusLine,
                        const char* body, size_t bodyLength) {
  // One buffer and one write: the core waits up to ten seconds per write for a
  // peer that has stopped acknowledging, so two writes could hold this task twice as long.
  char response[160 + STATUS_BODY_MAX_BYTES];
  int length = snprintf(response, sizeof(response),
                        "HTTP/1.1 %s\r\nContent-Type: application/json\r\n"
                        "Content-Length: %u\r\nCache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        statusLine, static_cast<unsigned>(bodyLength));
  if (length < 0 || static_cast<size_t>(length) + bodyLength > sizeof(response)) {
    Serial.println("Status reply did not fit its buffer; nothing sent.");
    return;
  }
  memcpy(response + length, body, bodyLength);
  size_t total = static_cast<size_t>(length) + bodyLength;
  if (client.write(reinterpret_cast<const uint8_t*>(response), total) != total) {
    // The core has already closed the connection; the client sees the failure.
    Serial.println("Status reply was not delivered in full.");
  }
}
