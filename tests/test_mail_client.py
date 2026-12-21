"""Compile the installed library's actual functions against timed TCP fixtures."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
LIBRARY = None


def function(source: str, signature: str) -> str:
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    position = opening + 1
    while depth:
        depth += (source[position] == "{") - (source[position] == "}")
        position += 1
    return source[start:position]


class MailClientRegression(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("g++")
        if not compiler:
            raise RuntimeError("g++ is required for the library regression tests")
        smtp = (LIBRARY / "src/ESP_Mail_SMTP.h").read_text()
        client = (LIBRARY / "src/ESP_Mail_Client.cpp").read_text()
        ssl = (LIBRARY / "src/client/SSLClient/client/BSSL_SSL_Client.cpp").read_text()
        methods = [
            function(client, "int ESP_Mail_Client::readLine("),
            "template<class T>\n" + function(client, "bool ESP_Mail_Client::readResponse("),
            function(smtp, "void ESP_Mail_Client::getResponseStatus("),
            function(smtp, "bool ESP_Mail_Client::handleSMTPResponse("),
            function(ssl, "void BSSL_SSL_Client::stop()"),
        ]
        fixtures = r'''
int main(int argc, char **argv) {
  try {
    require(argc == 2, "fixture required");
    std::string test = argv[1];
    ESP_Mail_Client mail;
    SMTPSession smtp;
    smtp.client.timeout = 300;
    if (test == "fragmented-greeting") {
      smtp.client.packets = {{1, "250-Hello\r\n250-PIPELINING\r\n"},
                            {100, "250-STARTTLS\r\n250 SIZE 1000\r\n"}};
      require(mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_greeting,
              esp_mail_smtp_status_code_250, -4), "fragmented greeting rejected");
      require(mail.capabilities.size() == 4, "greeting ended before final line");
      require(clockMs < 250, "terminal response did not complete promptly");
    } else if (test == "one-byte-first-packet") {
      smtp.client.packets = {{1, "2"}, {20, "20 service ready\r\n"}};
      require(mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_initial_state,
              esp_mail_smtp_status_code_220, -4), "single initial byte rejected");
    } else if (test == "short-terminal-response") {
      smtp.client.packets = {{1, "250 OK\r\n"}};
      require(mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_greeting,
              esp_mail_smtp_status_code_250, -4), "short terminal reply rejected");
      require(clockMs < 100, "short final line waited for nonexistent data");
    } else if (test == "incomplete-multiline-timeout") {
      smtp.client.timeout = 80;
      smtp.client.packets = {{1, "250-Hello\r\n"}};
      require(!mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_greeting,
              esp_mail_smtp_status_code_250, -4), "incomplete response accepted");
      require(clockMs >= 80 && clockMs <= 100, "continuation gap did not use timeout");
      require(!smtp.connected(), "timeout did not close TCP");
    } else if (test == "partial-line-timeout") {
      smtp.client.timeout = 40;
      smtp.client.packets = {{1, "220 unfinished"}};
      require(!mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_initial_state,
              esp_mail_smtp_status_code_220, -4), "partial line accepted");
      require(clockMs < 100, "milliseconds were treated as seconds");
      require(mail.allocations == 0, "timeout leaked the response allocation");
    } else if (test == "disconnect-mid-line") {
      smtp.client.packets = {{1, "250 accepted"}};
      smtp.client.disconnectAt = 30;
      require(!mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_greeting,
              esp_mail_smtp_status_code_250, -4), "truncated positive response accepted");
    } else if (test == "empty-terminal-text" || test == "code-only-reply") {
      smtp.client.packets = {{1, test == "empty-terminal-text" ? "250 \r\n" : "250\r\n"}};
      require(mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_greeting,
              esp_mail_smtp_status_code_250, -4), "valid terminal reply without text rejected");
      require(clockMs < 100, "empty final line waited for nonexistent data");
    } else if (test == "negative-reply") {
      smtp.client.packets = {{1, "421 temporarily unavailable\r\n"}};
      require(!mail.handleSMTPResponse(&smtp, esp_mail_smtp_cmd_greeting,
              esp_mail_smtp_status_code_250, -4), "negative response accepted");
    } else if (test == "plain-socket-stop") {
      BSSL_SSL_Client socket;
      socket._basic_client = &smtp.client;
      socket.stop();
      require(!smtp.connected(), "pre-TLS socket survived stop");
      require(smtp.client.stops == 1, "raw TCP was not closed exactly once");
    } else if (test == "tls-socket-stop") {
      BSSL_SSL_Client socket;
      socket._basic_client = &smtp.client;
      socket._secure = true;
      socket.stop();
      require(!smtp.connected(), "TLS socket survived stop");
    } else {
      throw std::runtime_error("unknown fixture");
    }
    require(mail.allocations == 0, "response memory leaked");
    std::cout << "PASS " << test << '\n';
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
'''
        cls.workspace = tempfile.TemporaryDirectory(prefix="mail-regression-")
        folder = Path(cls.workspace.name)
        source = folder / "regression.cpp"
        source.write_text((HERE / "mail_client_harness.h").read_text() + "\n" + "\n".join(methods) + fixtures)
        cls.executable = folder / "regression"
        built = subprocess.run(
            [compiler, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-parameter", str(source), "-o", str(cls.executable)],
            capture_output=True, text=True, timeout=30,
        )
        if built.returncode:
            cls.workspace.cleanup()
            raise RuntimeError(built.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.workspace.cleanup()

    def test_actual_library_functions(self):
        for fixture in [
            "fragmented-greeting", "one-byte-first-packet", "short-terminal-response",
            "incomplete-multiline-timeout", "partial-line-timeout", "negative-reply",
            "plain-socket-stop", "tls-socket-stop", "disconnect-mid-line",
            "empty-terminal-text", "code-only-reply",
        ]:
            with self.subTest(fixture=fixture):
                result = subprocess.run(
                    [str(self.executable), fixture], capture_output=True, text=True, timeout=5,
                )
                self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("library", type=Path)
    args = parser.parse_args()
    LIBRARY = args.library.resolve()
    unittest.main(argv=[__file__], verbosity=2)