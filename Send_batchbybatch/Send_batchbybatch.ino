
#include <WiFi.h>
#include <WiFiManager.h>
#include <HTTPClient.h>

#include <SPI.h>
#include <LittleFS.h>
#include <Adafruit_PN532.h>
#include <ArduinoJson.h>
#include <Preferences.h>

#include <time.h>
#include <sys/time.h>

// ==================================================
// 1. CONFIGURATION
// ==================================================

const char *DEVICE_ID = "demo";

 const char *API_URL =
    "http://192.168.1.139:8000/api/attendance";
// const char *API_URL =
    // "http://192.168.1.199:8000/api/attendance";



const double LATITUDE = 27.66;
const double LONGITUDE = 85.36;

// PN532 software SPI pins
#define PN532_SCK 18
#define PN532_MISO 19
#define PN532_MOSI 23
#define PN532_SS 5

const char *FILE_PATH = "/attendance.bin";
const size_t ONLINE_BATCH_SIZE = 10;
const size_t OFFLINE_BATCH_SIZE = 100;
const size_t MIN_UPLOAD_RECORDS = 10;

// Upload progress is stored in ESP32 NVS, not in another LittleFS file.
const char *PREF_NAMESPACE = "attendance";
const char *PREF_OFFSET_KEY = "uploadOffset";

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

Preferences uploadPreferences;

// ==================================================
// 3. GLOBAL VARIABLES
// ==================================================

String lastUID = "";

bool timeReady = false;
bool absenceTiming = false;

unsigned long absenceStart = 0;
unsigned long lastSyncTime = 0;
unsigned long lastWiFiRetry = 0;

const unsigned long UPLOAD_IDLE_INTERVAL = 1UL * 60UL * 1000UL;
unsigned long lastCardScanTime = 0;
// True when records were collected while WiFi was disconnected.
bool offlineBacklog = false;

uint32_t uploadOffset = 0;
bool uploadProgressReady = false;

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
// 7A. INITIALIZE AND MANAGE UPLOAD PROGRESS (NVS)
// ==================================================

bool initializeUploadProgress()
{
    if (!uploadPreferences.begin(PREF_NAMESPACE, false))
    {
        Serial.println("NVS Upload Progress Initialization Failed!");
        return false;
    }

    uploadOffset = uploadPreferences.getUInt(PREF_OFFSET_KEY, 0);

    File file = LittleFS.open(FILE_PATH, "r");

    if (!file)
    {
        Serial.println("Unable to Check Attendance File for Upload Offset!");
        return false;
    }

    size_t fileSize = file.size();
    file.close();

    // Recover safely if the file was cleared but the ESP32 restarted
    // before the old offset could be reset in NVS.
    if (uploadOffset > fileSize ||
        uploadOffset % sizeof(AttendanceRecord) != 0)
    {
        Serial.println("Invalid Saved Upload Offset. Resetting to 0...");
        uploadOffset = 0;
        uploadPreferences.putUInt(PREF_OFFSET_KEY, uploadOffset);
    }

    uploadProgressReady = true;

    Serial.print("Saved Upload Offset: ");
    Serial.print(uploadOffset);
    Serial.println(" bytes");

    return true;
}

bool saveUploadOffset(uint32_t newOffset)
{
    size_t written = uploadPreferences.putUInt(
        PREF_OFFSET_KEY,
        newOffset
    );

    if (written != sizeof(uint32_t))
    {
        Serial.println("Failed to Save Upload Offset in NVS!");
        return false;
    }

    uploadOffset = newOffset;
    return true;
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
    lastCardScanTime = millis();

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
// 12. SEND BINARY ATTENDANCE TO FASTAPI IN BATCHES
// ==================================================


bool syncAttendance()
{
    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("WiFi Not Connected!");
        return false;
    }

    if (!uploadProgressReady)
    {
        Serial.println("Upload Progress Storage Not Ready!");
        return false;
    }

    File file = LittleFS.open(FILE_PATH, "r");

    if (!file)
    {
        Serial.println("Binary Attendance File Not Found!");
        return false;
    }

    size_t fileSize = file.size();

    if (fileSize == 0)
    {
        file.close();

        if (uploadOffset != 0)
        {
            saveUploadOffset(0);
        }

        offlineBacklog = false;

        Serial.println("No Attendance Records to Upload!");
        return true;
    }

    if (fileSize % sizeof(AttendanceRecord) != 0)
    {
        file.close();
        Serial.println("Binary File Size Is Invalid! Partial Record Found.");
        return false;
    }

    // Validate saved upload offset.
    if (uploadOffset > fileSize ||
        uploadOffset % sizeof(AttendanceRecord) != 0)
    {
        Serial.println("Invalid Upload Offset. Resetting...");

        if (!saveUploadOffset(0))
        {
            file.close();
            return false;
        }
    }

    // All records already uploaded.
    if (uploadOffset == fileSize)
    {
        file.close();
        return clearUploadedRecords();
    }

    // Count pending records.
    size_t pendingRecords =
        (fileSize - uploadOffset) / sizeof(AttendanceRecord);

    Serial.println("\n========== ATTENDANCE SYNC ==========");
    Serial.print("Pending Records: ");
    Serial.println(pendingRecords);

    // Select batch size.
    size_t batchSize;

    if (offlineBacklog)
    {
        batchSize = OFFLINE_BATCH_SIZE; //100

        Serial.println("Offline Backlog Detected!");
        Serial.println("Using 100 Records Per Batch.");
    }
    else
    {
        batchSize = ONLINE_BATCH_SIZE; //10

        Serial.println("Normal Online Upload.");
        Serial.println("Using 10 Records Per Batch.");

        // Wait for minimum 10 records before starting.
        // Interrupted uploads will resume even below 10.
        if (!offlineBacklog &&
            uploadOffset == 0 &&
            pendingRecords < MIN_UPLOAD_RECORDS)
        {
            // Wait until 5 minutes have passed since last scan.
            if (lastCardScanTime == 0 ||
                millis() - lastCardScanTime < UPLOAD_IDLE_INTERVAL)
            {
                Serial.println("Waiting for 10 Records or 1 Minutes Inactivity...");
                file.close();
                return true;
            }

            Serial.println("1 Minutes Inactivity Detected!");
            Serial.println("Uploading Available Records...");
        }
    }

    uint32_t totalRecords =
        fileSize / sizeof(AttendanceRecord);

    Serial.print("Total Records: ");
    Serial.println(totalRecords);

    uint32_t batchNumber = 1;

    // Upload batches until all records are acknowledged.
    while (uploadOffset < fileSize)
    {
        if (WiFi.status() != WL_CONNECTED)
        {
            Serial.println("WiFi Disconnected During Upload!");
            file.close();
            return false;
        }

        if (!file.seek(uploadOffset, SeekSet))
        {
            Serial.println("Unable to Seek to Next Batch!");
            file.close();
            return false;
        }

        JsonDocument doc;
        doc["deviceIdentifier"] = DEVICE_ID;

        JsonArray punchCards =
            doc["punchCards"].to<JsonArray>();

        AttendanceRecord record;
        size_t batchRecords = 0;

        while (batchRecords < batchSize &&
               file.read(
                   (uint8_t *)&record,
                   sizeof(record)
               ) == sizeof(record))
        {
            JsonObject punch = punchCards.add<JsonObject>();

            char cardUID[9];

            snprintf(
                cardUID,
                sizeof(cardUID),
                "%02X%02X%02X%02X",
                record.cardUID[0],
                record.cardUID[1],
                record.cardUID[2],
                record.cardUID[3]
            );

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

            batchRecords++;
        }

        if (batchRecords == 0)
        {
            Serial.println("No Records Read for This Batch!");
            file.close();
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
            file.close();
            return false;
        }

        http.addHeader("Content-Type", "application/json");

        Serial.println("\nSending Attendance Batch...");
        Serial.print("Batch Number: ");
        Serial.println(batchNumber);

        Serial.print("Records in Batch: ");
        Serial.println(batchRecords);

        Serial.print("Starting File Offset: ");
        Serial.println(uploadOffset);

        int httpResponseCode = http.POST(payload);

        Serial.print("HTTP Response: ");
        Serial.println(httpResponseCode);

        if (httpResponseCode >= 200 &&
            httpResponseCode < 300)
        {
            Serial.println("Batch Accepted by Server!");

            String responseBody = http.getString();

            Serial.println("Server Response:");
            Serial.println(responseBody);

            http.end();

            uint32_t nextOffset =
                uploadOffset +
                (uint32_t)(batchRecords * sizeof(AttendanceRecord));

            // Save progress only after successful response.
            if (!saveUploadOffset(nextOffset))
            {
                Serial.println("Upload Offset Save Failed!");
                file.close();
                return false;
            }

            Serial.print("Upload Progress Saved: ");
            Serial.print(uploadOffset);
            Serial.println(" bytes");
        }
        else
        {
            Serial.println("Batch Upload Failed!");

            if (httpResponseCode > 0)
            {
                Serial.println(http.getString());
            }
            else
            {
                Serial.println(
                    http.errorToString(httpResponseCode)
                );
            }

            http.end();
            file.close();

            Serial.println(
                "Batch Kept in LittleFS. It Will Retry Later."
            );

            return false;
        }

        batchNumber++;
    }

    file.close();

    Serial.println("\nAll Attendance Batches Uploaded Successfully!");

    // Clear file only after all batches are acknowledged.
    if (clearUploadedRecords())
    {
        offlineBacklog = false;
        Serial.println("Offline Backlog Cleared!");
        return true;
    }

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

    // File is now empty. Reset the in-memory offset and persist it in NVS.
    uploadOffset = 0;

    if (uploadProgressReady)
    {
        size_t written = uploadPreferences.putUInt(PREF_OFFSET_KEY, 0);

        if (written != sizeof(uint32_t))
        {
            Serial.println("Warning: Could Not Reset Upload Offset in NVS!");
            Serial.println("Offset Will Be Recovered on Next Boot.");
        }
    }

    Serial.println("All Uploaded Binary Records Cleared!");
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

    if (!initializeUploadProgress())
    {
        Serial.println("WARNING: Batch Upload Progress Is Not Available!");
    }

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
