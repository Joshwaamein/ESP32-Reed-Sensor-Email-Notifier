#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#define SILENT_MODE
#define ESP_MAIL_CLIENT_RESPONSE_BUFFER_SIZE 512
#define TCP_CLIENT_DEFAULT_TCP_TIMEOUT_SEC 30
using MB_String = std::string;
static unsigned long clockMs = 1;
unsigned long millis() { return clockMs; }
void yield_impl() {
  if (++clockMs > 100000) throw std::runtime_error("unbounded response wait");
}

enum esp_mail_smtp_command {
  esp_mail_smtp_cmd_initial_state, esp_mail_smtp_cmd_greeting,
  esp_mail_smtp_cmd_start_tls, esp_mail_smtp_cmd_logout,
  esp_mail_smtp_cmd_custom, esp_mail_smtp_cmd_auth_xoauth2,
  esp_mail_smtp_cmd_chunk_termination
};
enum esp_mail_smtp_status_code {
  esp_mail_smtp_status_code_0 = 0, esp_mail_smtp_status_code_220 = 220,
  esp_mail_smtp_status_code_250 = 250, esp_mail_smtp_status_code_251 = 251,
  esp_mail_smtp_status_code_334 = 334, esp_mail_smtp_status_code_421 = 421
};
constexpr int MAIL_CLIENT_ERROR_CONNECTION_CLOSED = -1;
constexpr int MAIL_CLIENT_ERROR_READ_TIMEOUT = -2;
constexpr int SMTP_STATUS_XOAUTH2_AUTH_FAILED = -3;
struct esp_mail_smtp_response_status_t {
  int id = 0, errorCode = 0, statusCode = 0;
  MB_String text;
};

struct FakeClient {
  std::vector<std::pair<unsigned long, std::string>> packets;
  std::string buffer;
  size_t next = 0;
  bool open = true;
  unsigned long timeout = 40;
  unsigned long disconnectAt = 0;
  int stops = 0;
  int available() {
    while (next < packets.size() && packets[next].first <= clockMs) {
      buffer += packets[next++].second;
    }
    return static_cast<int>(buffer.size());
  }
  int read() {
    if (!available()) return -1;
    unsigned char value = buffer.front();
    buffer.erase(0, 1);
    return value;
  }
  bool connected() {
    if (disconnectAt && clockMs >= disconnectAt) open = false;
    return open;
  }
  unsigned long tcpTimeout() { return timeout; }
  void stop() { open = false; ++stops; }
  void flush() {}
};
using ESP_Mail_TCPClient = FakeClient;
struct IMAPSession {};
struct SMTPSession {
  FakeClient client;
  esp_mail_smtp_command _smtp_cmd = esp_mail_smtp_cmd_initial_state;
  esp_mail_smtp_response_status_t _responseStatus;
  bool _canForward = false, _chunkedEnable = false;
  int _commandID = 0, _chunkCount = 0;
  void (*_customCmdResCallback)(esp_mail_smtp_response_status_t) = nullptr;
  bool connected() { return client.connected(); }
};

class ESP_Mail_Client {
 public:
  IMAPSession *imap = nullptr;
  std::vector<std::string> capabilities;
  int allocations = 0;
  template<class T> T allocMem(size_t count) {
    ++allocations;
    return reinterpret_cast<T>(new char[count]());
  }
  void freeMem(char **ptr) {
    if (*ptr) { delete[] *ptr; *ptr = nullptr; --allocations; }
  }
  template<class T> bool reconnect(T smtp, unsigned long start = 0) {
    if (start && millis() - start > smtp->client.tcpTimeout()) {
      smtp->client.stop();
      return false;
    }
    return true;
  }
  template<class T> bool connected(T smtp) { return smtp->connected(); }
  template<class T> void closeTCPSession(T smtp) { smtp->client.stop(); }
  template<class T, class U> void errorStatusCB(T, U, int, bool) {}
  bool handleSMTPError(SMTPSession *, int, bool) { return false; }
  bool isOAuthError(char *, int, int &, int) { return false; }
  void parseAuthCapability(SMTPSession *, char *line) { capabilities.emplace_back(line); }
  int readLine(ESP_Mail_TCPClient *, char *, int, bool, int &, bool &, unsigned long, bool &);
  template<class T> bool readResponse(T, char *, int, int &, bool, int &, MB_String &);
  void getResponseStatus(const char *, esp_mail_smtp_status_code, int, esp_mail_smtp_response_status_t &);
  bool handleSMTPResponse(SMTPSession *, esp_mail_smtp_command, esp_mail_smtp_status_code, int);
};

struct FakeSession { void *getSession() { return nullptr; } };
constexpr int BR_SSL_CLOSED = 0;
void br_ssl_engine_get_session_parameters(void *, void *) {}
int br_ssl_engine_current_state(void *) { return BR_SSL_CLOSED; }
const unsigned char *br_ssl_engine_recvapp_buf(void *, size_t *) { return nullptr; }
void br_ssl_engine_recvapp_ack(void *, size_t) {}
class BSSL_SSL_Client {
 public:
  bool _secure = false;
  FakeSession *_session = nullptr;
  FakeClient *_basic_client = nullptr;
  void *_eng = nullptr;
  const unsigned char *_recvapp_buf = nullptr;
  size_t _recvapp_len = 0;
  bool connected() { return _basic_client && _basic_client->connected(); }
  void flush() {}
  void mFreeSSL() { _secure = false; }
  void stop();
};

void require(bool passed, const char *message) {
  if (!passed) throw std::runtime_error(message);
}