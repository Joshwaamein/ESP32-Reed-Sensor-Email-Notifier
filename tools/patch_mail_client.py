"""Apply checked SMTP recovery fixes to an ESP Mail Client 3.4.24 build copy."""

import argparse
import hashlib
from pathlib import Path


PATCHES = {
    "src/ESP_Mail_SMTP.h": (
        "6e328340d340dbe4067b2fa05e313bd4be5512e2e49fe0a95059f656deb79653",
        [
            ("        s = smtp_cmd_post_tokens[esp_mail_smtp_command_helo];\n"
             "        appendDomain(s, smtp->_session_cfg->login.user_domain.c_str());\n\n"
             "        if (!smtpSend(smtp, s.c_str(), true) == ESP_MAIL_CLIENT_TRANSFER_DATA_FAILED)",
             "        s = smtp_cmd_post_tokens[esp_mail_smtp_command_helo];\n"
             "        appendDomain(s, smtp->_session_cfg->login.user_domain.c_str());\n\n"
             "        if (smtpSend(smtp, s.c_str(), true) == ESP_MAIL_CLIENT_TRANSFER_DATA_FAILED)"),
            ("    dataTime = millis();\n\n    if (chunkBufSize > 1)\n",
             "    dataTime = millis();\n\n    if (chunkBufSize > 0)\n"),
            ("            if (chunkBufSize <= 0)\n                break;",
             "            // A gap between TCP packets does not finish an SMTP reply.\n"
             "            if (chunkBufSize <= 0)\n                continue;"),
            ("                {\n                    closeTCPSession<SMTPSession *>(smtp);\n"
             "                    errorStatusCB<SMTPSession *, IMAPSession *>(smtp, this->imap, MAIL_CLIENT_ERROR_READ_TIMEOUT, false);",
             "                {\n                    freeMem(&response);\n"
             "                    closeTCPSession<SMTPSession *>(smtp);\n"
             "                    errorStatusCB<SMTPSession *, IMAPSession *>(smtp, this->imap, MAIL_CLIENT_ERROR_READ_TIMEOUT, false);"),
            ("                                if (!reconnect(smtp, dataTime))\n                                    return false;",
             "                                if (!reconnect(smtp, dataTime))\n"
             "                                {\n                                    freeMem(&response);\n"
             "                                    return false;\n                                }"),
            ("completedResponse = smtp->_responseStatus.statusCode > 0 && status.text.length() > minResLen;",
             "// A numeric code followed by a space is the terminal line.\n"
             "                    completedResponse = smtp->_responseStatus.statusCode > 0;"),
            ("    uint8_t minResLen = 5;", "    uint8_t minResLen = 3;"),
            ("        if ((int)strlen(buf) > codeLength && (buf[codeLength] == ' ' || buf[codeLength] == '-') && textLength > 0)",
             "        if ((int)strlen(buf) >= codeLength &&\n"
             "            buf[0] >= '0' && buf[0] <= '9' && buf[1] >= '0' && buf[1] <= '9' &&\n"
             "            buf[2] >= '0' && buf[2] <= '9' &&\n"
             "            (buf[codeLength] == ' ' || buf[codeLength] == '-' || buf[codeLength] == 0))"),
            ("            if (buf[codeLength] == ' ')\n                status.statusCode = code;",
             "            if (buf[codeLength] != '-')\n                status.statusCode = code;"),
            ("            if (code == esp_mail_smtp_status_code_334 || code >= esp_mail_smtp_status_code_421)",
             "            if (textLength > 0 && (code == esp_mail_smtp_status_code_334 || code >= esp_mail_smtp_status_code_421))"),
            ("    if (!_sessionLogin)\n        return true;\n\n"
             "    _loginStatus = MailClient.smtpAuth(this, _sessionSSL);\n\n    return _loginStatus;",
             "    if (!_sessionLogin)\n        return true;\n\n"
             "    _loginStatus = MailClient.smtpAuth(this, _sessionSSL);\n"
             "    if (!_loginStatus)\n        MailClient.closeTCPSession<SMTPSession *>(this);\n\n"
             "    return _loginStatus;"),
        ],
    ),
    "src/ESP_Mail_Client.cpp": (
        "476ff16f9c9d2cfe6fe4c4d6aa83c77bcdcf0bb671bde0af994e2027586cd1c9",
        [
            ("if (millis() - ms >= timeoutSec * 1000)",
             "// tcpTimeout() already returns milliseconds.\n    if (millis() - ms >= timeoutSec)"),
            ("  }\n  return idx;\n}\n\ntemplate <class T>\nbool ESP_Mail_Client::readResponse",
             "  }\n  // A disconnect cannot turn a partial line into an acknowledgement.\n"
             "  if (!lineBreak && !ovf)\n    isTimeout = true;\n"
             "  return idx;\n}\n\ntemplate <class T>\nbool ESP_Mail_Client::readResponse"),
        ],
    ),
    "src/client/SSLClient/client/BSSL_SSL_Client.cpp": (
        "cb3f5f3642c9eab03b8d200f45127ab5a2b83e0f4bd4936943fa3de04465d7c9",
        [
            ("void BSSL_SSL_Client::stop()\n{\n    if (!_secure)\n        return;",
             "void BSSL_SSL_Client::stop()\n{\n    if (!_secure)\n    {\n"
             "        // STARTTLS can fail before an SSL engine exists. Close raw TCP too.\n"
             "        if (_basic_client)\n            _basic_client->stop();\n        return;\n    }"),
        ],
    ),
}

MARKER = "#pragma once\n#define ESP_MAIL_RECOVERY_PATCH_LEVEL 1\n"


def prepare_patch(path: Path, expected: str, replacements: list) -> bytes | None:
    original = path.read_bytes()
    newline = b"\r\n" if b"\r\n" in original else b"\n"
    text = original.decode().replace("\r\n", "\n")
    if hashlib.sha256(original).hexdigest() != expected:
        restored = text
        for old, new in reversed(replacements):
            if restored.count(new) != 1:
                raise ValueError(f"Unsupported or partially patched library file: {path}")
            restored = restored.replace(new, old)
        restored_bytes = restored.encode().replace(b"\n", newline)
        if hashlib.sha256(restored_bytes).hexdigest() != expected:
            raise ValueError(f"Library checksum mismatch: {path}")
        return None
    for old, new in replacements:
        if text.count(old) != 1:
            raise ValueError(f"Patch context is not unique in {path}")
        text = text.replace(old, new)
    return text.encode().replace(b"\n", newline)


def patch_library(library: Path) -> None:
    properties = (library / "library.properties").read_text().splitlines()
    if "version=3.4.24" not in properties:
        raise ValueError("Only ESP Mail Client 3.4.24 is supported")
    changes = []
    marker = library / "src/ESP_Mail_Recovery.h"
    if marker.exists() and marker.read_text() != MARKER:
        raise ValueError("Unexpected recovery patch marker")
    for name, (expected, replacements) in PATCHES.items():
        path = library / name
        changes.append((path, prepare_patch(path, expected, replacements)))
    for path, content in changes:
        if content is not None:
            path.write_bytes(content)
        print(f"{'patched' if content is not None else 'verified'}: {path.relative_to(library)}")
    marker.write_text(MARKER)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path, help="isolated library copy to patch")
    args = parser.parse_args()
    patch_library(args.library.resolve())