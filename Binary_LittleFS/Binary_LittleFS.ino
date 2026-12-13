
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>

#include <SPI.h>
#include <LittleFS.h>
#include <Adafruit_PN532.h>
#include <ArduinoJson.h>

#include <time.h>
#include <sys/time.h>

// ==================================================
// 1. CONFIGURATION
// ==================================================

const char *DEVICE_ID = "demo";

const char *API_URL =
    "http://192.168.1.139:8000/api/attendance";

const double LATITUDE = 27.66;
const double LONGITUDE = 85.36;

// PN532 software SPI pins
#define PN532_SCK 18
#define PN532_MISO 19
#define PN532_MOSI 23
#define PN532_SS 5

const char *FILE_PATH = "/attendance.bin";

// Binary attendance record: 8 bytes
struct __attribute__((packed)) AttendanceRecord {
    uint8_t cardUID[4];
    uint32_t punchTime;
};

// Timing
const unsigned long SYNC_INTERVAL = 15000;
const unsigned long WIFI_RETRY_INTERVAL = 30000;
const unsigned long CARD_REMOVAL_TIME = 1000;

// ==================================================
// 2. OBJECTS
// ==================================================

Adafruit_PN532 nfc(
    PN532_SCK,
    PN532_MISO,
    PN532_MOSI,
    PN532_SS
);

// ==================================================
// 3. GLOBAL VARIABLES
// ==================================================

String lastUID = "";

bool timeReady = false;
bool absenceTiming = false;

unsigned long absenceStart = 0;
unsigned long lastSyncTime = 0;
unsigned long lastWiFiRetry = 0;

// ==================================================
// 4. INITIALIZE CLOCK
// ==================================================

void initializeClock()
{
    configTime(
        0,                  // UTC offset
        0,                  // Daylight saving
        "pool.ntp.org",
        "time.google.com"
    );

    Serial.println("Synchronizing time with NTP...");

    struct tm timeInfo;

    if (getLocalTime(&timeInfo, 15000))
    {
        Serial.println("NTP Time Synchronized!");

        Serial.println(&timeInfo, "%Y-%m-%d %H:%M:%S");

        timeReady = true;
    }
    else
    {
        Serial.println("NTP Synchronization Failed!");

        timeReady = false;
    }
}
// ==================================================
// 5. CONVERT UID TO HEX STRING
// ==================================================

String uidToHex(const uint8_t *uid)
{
    char buffer[9];

    snprintf(
        buffer,
        sizeof(buffer),
        "%02X%02X%02X%02X",
        uid[0],
        uid[1],
        uid[2],
        uid[3]
    );

    return String(buffer);
}

// ==================================================
// 6. CONVERT UNIX TIME TO ISO 8601
// ==================================================

void timestampToISO(uint32_t timestamp, char *buffer, size_t size)
{
    time_t epoch = timestamp;

    struct tm timeInfo;

    gmtime_r(&epoch, &timeInfo);

    strftime(
        buffer,
        size,
        "%Y-%m-%dT%H:%M:%SZ",
        &timeInfo
    );
}

// ==================================================
// 7. INITIALIZE LITTLEFS
// ==================================================

void initializeLittleFS()
{
    if (!LittleFS.begin(false))
    {
        Serial.println("LittleFS Mount Failed!");
        while (true) delay(1000);
    }

    Serial.println("LittleFS Mounted Successfully!");

    if (!LittleFS.exists(FILE_PATH))
    {
        File file = LittleFS.open(FILE_PATH, "w");

        if (!file)
        {
            Serial.println("Binary File Creation Failed!");
            return;
        }

        file.close();

        Serial.println("Binary Attendance File Created!");
    }
}

// ==================================================
// 8. READ BINARY ATTENDANCE FILE
// ==================================================

void readAttendanceFile()
{
    Serial.println("\n----- LITTLEFS BINARY DATA -----");

    File file = LittleFS.open(FILE_PATH, "r");

    if (!file)
    {
        Serial.println("Attendance File Open Failed!");
        return;
    }

    size_t totalRecords =
        file.size() / sizeof(AttendanceRecord);

    Serial.print("Total Records: ");
    Serial.println(totalRecords);

    AttendanceRecord record;

    while (file.read(
        (uint8_t *)&record,
        sizeof(record)
    ) == sizeof(record))
    {
        Serial.print("Card UID: ");
        Serial.println(uidToHex(record.cardUID));

        char punchOn[21];

        timestampToISO(
            record.punchTime,
            punchOn,
            sizeof(punchOn)
        );

        Serial.print("Punch Time: ");
        Serial.println(punchOn);

        Serial.print("Binary Record Size: ");
        Serial.print(sizeof(record));
        Serial.println(" bytes");
    }

    file.close();

    Serial.println("-------------------------------");
}

// ==================================================
// 9. COUNT TOTAL SAVED NFC CARDS
// ==================================================

void countSavedCards()
{
    File file = LittleFS.open(FILE_PATH, "r");

    if (!file)
    {
        Serial.println("Attendance File Open Failed!");
        return;
    }

    size_t totalCards =
        file.size() / sizeof(AttendanceRecord);

    file.close();

    Serial.println("\n========== NFC CARD INFORMATION ==========");

    Serial.print("Total Cards Saved in LittleFS: ");
    Serial.println(totalCards);

    Serial.println("==========================================");
}

// ==================================================
// 10. READ NFC CARD UID
// ==================================================

String readCardUID()
{
    uint8_t uid[7];
    uint8_t uidLength = 0;

    bool success = nfc.readPassiveTargetID(
        PN532_MIFARE_ISO14443A,
        uid,
        &uidLength,
        100
    );

    if (!success)
    {
        return "";
    }

    // This binary record format supports 4-byte UIDs only.
    if (uidLength != 4)
    {
        Serial.print("Unsupported UID Length: ");
        Serial.print(uidLength);
        Serial.println(" bytes (Only 4-byte UID supported)");

        return "";
    }

    return uidToHex(uid);
}

// ==================================================
// 11. SAVE BINARY ATTENDANCE TO LITTLEFS
// ==================================================

bool saveAttendance(String cardUID)
{
    if (!timeReady)
    {
        Serial.println("Clock Not Ready!");
        return false;
    }

    time_t now = time(nullptr);

    if (now < 1704067200)
    {
        Serial.println("Invalid System Time!");
        return false;
    }

    // Validate 4-byte hexadecimal UID
    if (cardUID.length() != 8)
    {
        Serial.println("Invalid Card UID!");
        return false;
    }

    AttendanceRecord record = {};

    // Convert hexadecimal UID string into 4 raw bytes
    for (int i = 0; i < 4; i++)
    {
        String byteValue = cardUID.substring(i * 2, i * 2 + 2);

        record.cardUID[i] =
            (uint8_t)strtoul(byteValue.c_str(), nullptr, 16);
    }

    // Save Unix timestamp in 4 bytes
    record.punchTime = (uint32_t)now;

    // Append binary record
    File file = LittleFS.open(FILE_PATH, "a");

    if (!file)
    {
        Serial.println("Binary File Open Failed!");
        return false;
    }

    size_t written = file.write(
        (const uint8_t *)&record,
        sizeof(record)
    );

    file.close();

    if (written != sizeof(record))
    {
        Serial.println("Binary Record Write Failed!");
        return false;
    }

    Serial.println("\nAttendance Saved Successfully!");

    Serial.print("Card UID: ");
    Serial.println(uidToHex(record.cardUID));

    char punchOn[21];

    timestampToISO(
        record.punchTime,
        punchOn,
        sizeof(punchOn)
    );

    Serial.print("Punch Time: ");
    Serial.println(punchOn);

    Serial.print("Binary Record Size: ");
    Serial.print(sizeof(record));
    Serial.println(" bytes");

    return true;
}

// ==================================================
// GENERATE FAKE ATTENDANCE RECORDS FOR BACKLOG TEST
// ==================================================

void generateTestRecords(uint32_t totalRecords)
{
    if (!timeReady)
    {
        Serial.println("NTP Time Not Ready!");
        return;
    }

    size_t requiredSpace =
        totalRecords * sizeof(AttendanceRecord);

    size_t freeSpace =
        LittleFS.totalBytes() - LittleFS.usedBytes();

    Serial.println("\n===== BACKLOG TEST =====");

    Serial.print("Records to Generate: ");
    Serial.println(totalRecords);

    Serial.print("Required Space: ");
    Serial.print(requiredSpace);
    Serial.println(" bytes");

    Serial.print("Available Space: ");
    Serial.print(freeSpace);
    Serial.println(" bytes");

    if (requiredSpace > freeSpace)
    {
        Serial.println("FAILED: Not Enough LittleFS Space!");
        Serial.println("Data NOT Saved!");
        return;
    }

    File file = LittleFS.open(FILE_PATH, "a");

    if (!file)
    {
        Serial.println("FAILED: File Open Failed!");
        Serial.println("Data NOT Saved!");
        return;
    }

    uint32_t baseTime = (uint32_t)time(nullptr);

    uint32_t savedRecords = 0;
    uint32_t failedRecords = 0;

    for (uint32_t i = 1; i <= totalRecords; i++)
    {
        AttendanceRecord record = {};

        record.cardUID[0] = 0xFA;
        record.cardUID[1] = 0xCE;
        record.cardUID[2] = (i >> 8) & 0xFF;
        record.cardUID[3] = i & 0xFF;

        record.punchTime = baseTime - (totalRecords - i);

        size_t written = file.write(
            (const uint8_t *)&record,
            sizeof(record)
        );

        if (written == sizeof(record))
        {
            savedRecords++;
        }
        else
        {
            failedRecords++;

            Serial.print("FAILED to save record: ");
            Serial.println(i);

            break;
        }

        if (i % 1000 == 0)
        {
            Serial.print("Processed: ");
            Serial.print(i);
            Serial.print(" / ");
            Serial.println(totalRecords);
        }
    }

    file.close();

    Serial.println("\n===== TEST RESULT =====");

    Serial.print("Requested Records: ");
    Serial.println(totalRecords);

    Serial.print("Successfully Saved: ");
    Serial.println(savedRecords);

    Serial.print("Failed Records: ");
    Serial.println(failedRecords);

    if (savedRecords == totalRecords)
    {
        Serial.println("SUCCESS: All Data Saved to LittleFS!");
    }
    else
    {
        Serial.println("FAILED: Some Data Was NOT Saved!");
    }

    countSavedCards();

    Serial.println("=======================");
}

// ==================================================
// 12. SEND BINARY ATTENDANCE TO FASTAPI AS JSON
// ==================================================

bool syncAttendance()
{
    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("WiFi Not Connected!");
        return false;
    }

    File file = LittleFS.open(FILE_PATH, "r");

    if (!file)
    {
        Serial.println("Binary Attendance File Not Found!");
        return false;
    }

    if (file.size() == 0)
    {
        file.close();

        Serial.println("No Attendance Records to Upload!");
        return true;
    }

    JsonDocument doc;

    doc["deviceIdentifier"] = DEVICE_ID;

    JsonArray punchCards =
        doc["punchCards"].to<JsonArray>();

    AttendanceRecord record;

    while (file.read(
        (uint8_t *)&record,
        sizeof(record)
    ) == sizeof(record))
    {
        JsonObject punch = punchCards.add<JsonObject>();

        // Convert raw binary UID back to hexadecimal
        String cardUID = uidToHex(record.cardUID);

        // Convert Unix timestamp to ISO 8601
        char punchOn[21];

        timestampToISO(
            record.punchTime,
            punchOn,
            sizeof(punchOn)
        );

        punch["cardIdentifier"] = cardUID;
        punch["punchOn"] = punchOn;
        punch["latitude"] = LATITUDE;
        punch["longitude"] = LONGITUDE;
    }

    file.close();

    if (punchCards.size() == 0)
    {
        Serial.println("No Valid Binary Records Found!");
        return false;
    }

    String payload;

    serializeJson(doc, payload);

    HTTPClient http;

    http.setConnectTimeout(10000);
    http.setTimeout(30000);

    if (!http.begin(API_URL))
    {
        Serial.println("HTTP Connection Initialization Failed!");
        return false;
    }

    http.addHeader("Content-Type", "application/json");

    Serial.println("\nSending Attendance to FastAPI...");

    Serial.print("Records: ");
    Serial.println(punchCards.size());

    Serial.println("\n========== JSON PAYLOAD ==========");
    Serial.println(payload);
    Serial.println("==================================");

    int httpResponseCode = http.POST(payload);

    Serial.print("HTTP Response: ");
    Serial.println(httpResponseCode);

    if (httpResponseCode >= 200 && httpResponseCode < 300)
    {
        Serial.println("Server Accepted Attendance!");

        http.end();

        return clearUploadedRecords();
    }

    Serial.println("Attendance Upload Failed!");

    if (httpResponseCode > 0)
    {
        Serial.println(http.getString());
    }
    else
    {
        Serial.println(http.errorToString(httpResponseCode));
    }

    http.end();

    return false;
}

// ==================================================
// 13. CLEAR SUCCESSFULLY UPLOADED BINARY RECORDS
// ==================================================

bool clearUploadedRecords()
{
    File file = LittleFS.open(FILE_PATH, "w");

    if (!file)
    {
        Serial.println("Unable to Clear Binary Attendance File!");
        return false;
    }

    file.close();

    Serial.println("Uploaded Binary Records Cleared!");

    return true;
}

// ==================================================
// 14. WIFI RECONNECTION
// ==================================================

void reconnectWiFi()
{
    if (WiFi.status() == WL_CONNECTED)
    {
        if (!timeReady)
        {
            initializeClock();
        }

        return;
    }

    if (millis() - lastWiFiRetry >= WIFI_RETRY_INTERVAL)
    {
        lastWiFiRetry = millis();

        Serial.println("Trying WiFi Reconnection...");

        WiFi.reconnect();
    }
}

// ==================================================
// 15. SETUP
// ==================================================

void setup()
{
    Serial.begin(115200);

    delay(500);

    Serial.println("\nESP32 Attendance System Starting...");

    initializeLittleFS();

    initializeClock();

    // Initialize WiFi
    WiFiManager wifiManager;

    wifiManager.setConfigPortalTimeout(180);

    Serial.println("Connecting WiFi...");

    if (wifiManager.autoConnect("ESP32_Setup"))
    {
        Serial.println("WiFi Connected!");

        Serial.print("ESP32 IP: ");
        Serial.println(WiFi.localIP());
    }
    else
    {
        Serial.println("WiFi Unavailable!");

        Serial.println("Offline Attendance Mode!");
    }

    // Initialize PN532
    nfc.begin();

    uint32_t version = nfc.getFirmwareVersion();

    if (!version)
    {
        Serial.println("PN532 Not Found!");

        while (true)
        {
            delay(1000);
        }
    }

    Serial.println("PN532 Detected!");

    nfc.SAMConfig();

    Serial.println("NFC Reader Ready!");

    readAttendanceFile();

    Serial.println("\nSystem Ready!");
}

// ==================================================
// 16. MAIN LOOP
// ==================================================

void loop()
{
    if (Serial.available() > 0)
    {
        String command = Serial.readStringUntil('\n');
        command.trim();

        Serial.print("Received Command: ");
        Serial.println(command);

        if (command.equalsIgnoreCase("CARD"))
        {
            countSavedCards();
        }
        else if (command.equalsIgnoreCase("CLEAR"))
        {
            clearUploadedRecords();
        }
        else if (command.substring(0, 5).equalsIgnoreCase("TEST "))
        {
            String number = command.substring(5);
            number.trim();

            uint32_t totalRecords = number.toInt();

            if (totalRecords > 0)
            {
                Serial.println("Starting Fake Data Generation...");
                generateTestRecords(totalRecords);
            }
            else
            {
                Serial.println("Invalid Record Count!");
            }
        }
        else
        {
            Serial.println("Unknown Command!");
        }
        
    }

    // Reconnect WiFi when disconnected
    reconnectWiFi();

    // Read NFC card
    String currentUID = readCardUID();

    if (currentUID.length() > 0)
    {
        absenceTiming = false;

        // Prevent repeated scan while card remains present
        if (currentUID != lastUID)
        {
            Serial.println("\nCard Detected!");

            if (saveAttendance(currentUID))
            {
                lastUID = currentUID;
            }
        }
    }
    else
    {
        // Detect card removal
        if (lastUID.length() > 0)
        {
            if (!absenceTiming)
            {
                absenceTiming = true;

                absenceStart = millis();
            }

            if (millis() - absenceStart >= CARD_REMOVAL_TIME)
            {
                lastUID = "";

                absenceTiming = false;

                Serial.println("Card Removed!");
            }
        }
    }

    // Periodically synchronize records
    if (WiFi.status() == WL_CONNECTED)
    {
        if (millis() - lastSyncTime >= SYNC_INTERVAL)
        {
            lastSyncTime = millis();

            syncAttendance();
        }
    }

    delay(50);
}
