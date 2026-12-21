# ESP32 Reed Switch Email Notifier

This project uses an ESP32 microcontroller to monitor a magnetic reed switch, which is commonly used as a door or window sensor. When the sensor's state changes (e.g., a door is opened or closed), the ESP32 connects to Wi-Fi and sends an email notification to a specified address.

Two versions of the sketch are provided — one for **Gmail** and one for **Brevo (Sendinblue)** — so you can choose the email provider that best suits your needs.

## Features

- **Real-time Monitoring**: Detects when a door or window is opened or closed.
- **Email Alerts**: Sends immediate email notifications for any change in the sensor's status.
- **Preferred and Fallback Wi-Fi**: Tries the primary network first, uses a fallback when needed, and periodically retries the primary.
- **Queued Alerts (Brevo)**: Retains up to 32 transitions in order while Wi-Fi or SMTP is unavailable. Retries start 30 seconds after a failed attempt finishes.
- **Responsive Sensor (Brevo)**: A separate sampling task monitors GPIO23 during Wi-Fi and email waits.
- **LED Status Indicator**: The Brevo version keeps the built-in LED ON for open and OFF for closed, without email-confirmation blinking. The Gmail example retains its original blink behavior.
- **Simple Debouncing**: Implements a software debounce timer to prevent false triggers from sensor "bouncing."
- **Two SMTP Providers**: Choose between Gmail (App Password) or Brevo (SMTP key) for sending emails.
- **Status Page (Brevo)**: A read-only JSON page at `GET /status` on port 80, for a monitoring system to poll. It has no login, so use it only on a network you trust.

## Project Structure

```
├── README.md
├── gmail/
│   └── sketch.ino       # Gmail version (SMTP over SSL, port 465)
└── brevo/
    └── sketch.ino        # Brevo version (SMTP over STARTTLS, port 587)
```

## Hardware Requirements

- ESP32 Development Board
- Magnetic Reed Switch Sensor (2-wire type)
- Jumper Wires
- Micro-USB Cable for power and programming

## Wiring Diagram

The wiring is minimal because the project utilizes the ESP32's internal pull-up resistor, so no external resistors are needed.

- Connect one terminal of the reed switch to a **GND** pin on the ESP32.
- Connect the other terminal of the reed switch to **GPIO 23** on the ESP32.

```
+---------------------+         +-----------------+
|  ESP32 Dev Board    |         |   Reed Switch   |
|                     |         |                 |
|                 GND |<------->|   Terminal 1    |
|                     |         |                 |
|              GPIO23 |<------->|   Terminal 2    |
|                     |         +-----------------+
+---------------------+
```

*Note: The built-in LED is on GPIO 2, which requires no external wiring.*

## Software & Libraries

1. **Arduino IDE** or **PlatformIO**.
2. **ESP32 Board Support Package**: If using the Arduino IDE, ensure you have the ESP32 boards installed via the Board Manager.
3. **ESP_Mail_Client Library**: The Brevo build needs version **3.4.24** with the checked patch described below (the patch script accepts only that version), and ESP32 board package **3.3.12 or later**.

## Configuration

Before uploading, open the sketch for your chosen provider and fill in the `USER CONFIGURATION` section.

### Wi-Fi Credentials (both versions)

For the Brevo sketch, copy its example secrets file and edit only the ignored copy:

```bash
cp brevo/secrets.example.h brevo/secrets.h
```

Set the primary and fallback SSIDs/passwords plus the Brevo fields in
`brevo/secrets.h`. The file is excluded by `.gitignore`; do not commit it.
The primary is retried every five minutes while the device is using fallback.
Undelivered transitions are retained in a 32-entry RAM queue and sent oldest
first. If it fills, newer transitions are dropped, the serial health output
reports the count, and subsequent emails include an overflow warning. A reboot
or power loss clears the queue. Successful SMTP acceptance removes an event;
inbox receipt is a separate step, and retries after an ambiguous acknowledgement
can produce duplicates. Every email uses the original subject
`Alert: Sensor Status Changed!`, allowing the mail client to group alerts with
matching subjects. OPEN/CLOSED and observation time (or uptime before clock
sync) remain in the body. There is no event sequence counter or persistent
thread storage. Conversation grouping is controlled by the receiving mail
client; a matching subject alone does not guarantee it.

### Brevo build preparation

The checked patch fixes fragmented SMTP responses and socket cleanup before
STARTTLS in ESP Mail Client 3.4.24, plus its response timeout units. Apply it to
an isolated copy of that exact library, then select that copy for compilation.
Do not silently use an unpatched library. The script validates upstream file
checksums, rejects unexpected changes, and verifies an already-patched copy.

```sh
python3 tools/patch_mail_client.py /absolute/path/to/build-libraries/ESP_Mail_Client
python3 tests/test_mail_client.py /absolute/path/to/build-libraries/ESP_Mail_Client
```

The protocol tests compile the library's actual response and socket-stop
functions against timed TCP fixtures. They cover fragmented replies, a
single-byte first packet, short terminal responses, partial/incomplete timeouts,
negative replies and plain/TLS socket shutdown. The host tests need Python 3.11+
and a C++17 compiler; the firmware uses the existing ESP32 SDK and mail library,
with no additional firmware dependency.

Run the pure sensor/retry checks with:

```sh
g++ -std=c++17 -Wall -Wextra -Werror /absolute/path/to/repository/tests/test_door_state.cpp -o /absolute/path/to/test-output/door-test
/absolute/path/to/test-output/door-test
```

Run the status page request and JSON checks with:

```sh
python3 /absolute/path/to/repository/tests/test_status_http.py
```

These helper fixtures do not replace device tests of simultaneous sampling and
network failure. The FIFO is an SDK queue; full-queue and power-loss behavior
remain explicit limits rather than guaranteed lossless delivery.

The original fixed subject also has a source-contract regression check:

```sh
python3 /absolute/path/to/repository/tests/test_notification_contract.py
```

---

### Option 1: Gmail (`gmail/sketch.ino`)

Uses Gmail's SMTP server with SSL on port 465. Requires a Google **App Password**.

| Setting | Value |
|---|---|
| SMTP Host | `smtp.gmail.com` |
| SMTP Port | `465` (SSL) |
| Auth Email | Your Gmail address |
| Auth Password | A Google App Password |
| Sender | Same as your Gmail address |

**How to get a Gmail App Password:**

1. Go to your [Google Account Security settings](https://myaccount.google.com/security).
2. Enable **2-Step Verification** if not already enabled.
3. Go to **App passwords** (search for it in your Google Account settings).
4. Generate a new app password for "Mail" / "Other (ESP32)".
5. Copy the 16-character password into `AUTHOR_PASSWORD`.

```cpp
#define SMTP_HOST "smtp.gmail.com"
#define SMTP_PORT 465
#define AUTHOR_EMAIL "your.email@gmail.com"
#define AUTHOR_PASSWORD "YOUR_GMAIL_APP_PASSWORD"
#define RECIPIENT_EMAIL "recipient@example.com"
```

---

### Option 2: Brevo (`brevo/sketch.ino`)

Uses Brevo's SMTP relay with STARTTLS on port 587. Requires a Brevo **SMTP key**.

| Setting | Value |
|---|---|
| SMTP Host | `smtp-relay.brevo.com` |
| SMTP Port | `587` (STARTTLS) |
| Auth Email | Your Brevo login email |
| Auth Password | Your Brevo SMTP key |
| Sender | A verified sender address from your Brevo account |

**How to get a Brevo SMTP key:**

1. Sign up or log in at [brevo.com](https://www.brevo.com/).
2. Go to **Settings → SMTP & API**.
3. Copy your SMTP key (starts with `xsmtpsib-`).
4. Make sure your sender domain/email is verified in Brevo.

```cpp
#define SMTP_HOST "smtp-relay.brevo.com"
#define SMTP_PORT 587
#define AUTHOR_EMAIL "your.brevo.login@example.com"
#define AUTHOR_PASSWORD "YOUR_BREVO_SMTP_KEY"
#define SENDER_EMAIL "alerts@yourdomain.com"
#define RECIPIENT_EMAIL "recipient@example.com"
```

> **Note:** With Brevo, the sender email (`SENDER_EMAIL`) can be different from the authentication email (`AUTHOR_EMAIL`), as long as the sender domain is verified in your Brevo account.

---

## How It Works

The following describes the Brevo version. The Gmail example is unchanged.

1. **Setup**: Configure GPIO23 with its internal pull-up and GPIO2 as the LED. The initial state sets the LED but does not generate an email.
2. **Sampling**: A dedicated task samples every 5ms and accepts a change after 50ms of stable input. Network calls cannot block this task. It alone controls the LED and adds transitions to the queue.
3. **Delivery**: The main loop sends the oldest queued event using a fresh TCP connection with STARTTLS. The mail session and its configuration have matching lifetimes; failed connections are closed before retry. Failed attempts leave that event in place. SMTP response waits have a ten-second limit, and retries wait 30 seconds after the failure completes.
4. **Wi-Fi**: On boot or disconnection, try primary then fallback. Both failing leaves the queue intact and starts a ten-second reconnect cooldown, without repeatedly rebooting. On fallback, retry primary every five minutes. The sensor continues sampling throughout.
5. **Diagnostics**: Serial output at 115200 baud reports event acceptance, SMTP error codes, uptime, current door state, Wi-Fi status, queue depth, dropped transitions and free memory. Health output is nominally every minute but can be delayed by a network call. It is a local diagnostic, not an independent offline alert.
6. **Status page**: A separate task answers `GET /status` on port 80 with one JSON object: firmware label, uptime, clock, reset reason, door state, change count and last change time, Wi-Fi profile (`primary` or `fallback`), signal strength, queued and dropped alerts, accepted and failed email attempts, free memory and stack marks. It is plain HTTP with no login, so anything on the same network can read the door state. It accepts only that one request, limits a request to 512 bytes and 2 seconds, and uses the core's plain TCP server, not its web server library. A device that is off cannot answer, so silence needs its own alert.

### Bench test

With no switch attached, GPIO23 reads OPEN and produces no transition. Connect
only GPIO23 to GND for at least 50ms to simulate CLOSED; remove it to simulate
OPEN. Do not connect either signal to 3V3 or 5V. The blue LED should immediately
follow the debounced state, even while email is retrying. Test several cycles
and check both the serial SMTP acceptance and actual inbox delivery.

Wi-Fi association does not prove Internet/SMTP reachability. A working primary
network with failed upstream delivery keeps retrying SMTP; it does not select
fallback solely because an email failed. RAM queue survival across a power loss
is not provided.

## Upload and Run

1. Install the necessary software and libraries as described above.
2. Choose either the `gmail/` or `brevo/` sketch and fill in your credentials.
3. Connect your ESP32 to your computer via USB.
4. In the Arduino IDE, select your ESP32 board model and the correct COM port.
5. Click **Upload** to flash the code to the device.
6. Open the Serial Monitor at a baud rate of `115200` to see status messages and debug information.

For a command-line build, stage the Brevo sketch as a directory whose main
`.ino` filename matches the directory, include `door_state.h`, `status_http.h` and the private
`secrets.h`, and select the patched library copy. Keep compiled images private:
they contain credentials even though the source header is gitignored. Remove
the private staging header once the build finishes.

## Support

If this project is useful to you, consider supporting it:

- [Buy Me a Coffee](https://buymeacoffee.com/joshmein)
- BTC: `bc1qt4r02qp2w3gt8qfdepg89cmtfaaf6at33qd44r`
- ETH: `0xdBE0d9a2737cBB627F55c33Ac06AD66743731E15`
- XRP: `rPgJhTe2prZnrMFoUZ3pJj9MMKLmyDUy65`
