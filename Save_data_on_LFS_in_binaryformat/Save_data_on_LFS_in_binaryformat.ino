// save_data on lfs in binary format
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <time.h>
#include <Adafruit_PN532.h>
#include <string.h>

// =====================================
// PN532 CONFIGURATION
// =====================================

#define PN532_SCK  18
#define PN532_MISO 19
#define PN532_MOSI 23
#define PN532_SS   5

Adafruit_PN532 nfc(
  PN532_SCK,
  PN532_MISO,
  PN532_MOSI,
  PN532_SS
);

// =====================================
// GLOBAL VARIABLES
// =====================================

bool cardWasPresent = false;
bool filesystemReady = false;
bool nfcReady = false;

unsigned long totalCards = 0;

const char *FILE_PATH = "/attendance.bin";

const uint8_t MAX_UID_LENGTH = 10;

const uint32_t TEST_TIMESTAMP = 1796034600;

// =====================================
// BINARY RECORD STRUCTURE
// =====================================

struct __attribute__((packed)) AttendanceRecord {

  uint8_t uidLength;

  uint8_t uid[MAX_UID_LENGTH];

  uint32_t timestamp;

};

const size_t RECORD_SIZE = sizeof(AttendanceRecord);

// =====================================
// FUNCTION DECLARATIONS
// =====================================

void initializeNFC();
void checkNFCCard();
void saveNFCCard(uint8_t *uid, uint8_t uidLength);

void loadRecordCount();
void countRecords();
void fillBacklog(unsigned long totalRecords);
void clearRecords();

bool readRecord(File &file, AttendanceRecord &record);

String uidToHex(AttendanceRecord &record);
String timestampToISO(uint32_t timestamp);
void convertToJSON();

// =====================================
// SETUP
// =====================================

void setup() {

  Serial.begin(115200);

  delay(1000);

  Serial.println("\n===== ESP32 BINARY STORAGE =====");

  // Initialize LittleFS

  filesystemReady = LittleFS.begin(false);

  if (!filesystemReady) {

    Serial.println("LittleFS Mount Failed!");
    Serial.println("Existing data has NOT been auto-formatted.");

  } else {

    Serial.println("LittleFS Mounted Successfully!");

    Serial.print("Total Space: ");
    Serial.println(LittleFS.totalBytes());

    Serial.print("Used Space: ");
    Serial.println(LittleFS.usedBytes());

    Serial.print("Free Space: ");
    Serial.println(LittleFS.totalBytes() - LittleFS.usedBytes());

    Serial.print("Record Size: ");
    Serial.print(RECORD_SIZE);
    Serial.println(" bytes");

    // Load previously saved record count
    loadRecordCount();

    Serial.print("Previously Saved Records: ");
    Serial.println(totalCards);
  }

  // Initialize NFC independently of LittleFS

  initializeNFC();

  // Serial commands

  Serial.println("\nAvailable Commands:");

  Serial.println("COUNT - Show saved record count");
  Serial.println("JSON  - Convert binary records to JSON");
  Serial.println("FILL  - Generate test records");
  Serial.println("CLEAR - Delete all records");

}

// =====================================
// LOOP
// =====================================

void loop() {

  checkNFCCard();

  if (Serial.available()) {

    String command = Serial.readStringUntil('\n');

    command.trim();
    command.toUpperCase();

    if (command == "COUNT") {

      countRecords();

    }

    else if (command == "JSON") {

      convertToJSON();

    }

    else if (command == "FILL") {

      fillBacklog(1000);

    }

    else if (command == "CLEAR") {

      clearRecords();

    }

    else {

      Serial.println("Invalid Command!");

    }

  }

}

// =====================================
// LOAD EXISTING RECORD COUNT
// =====================================

void loadRecordCount() {

  totalCards = 0;

  if (!filesystemReady) {
    return;
  }

  if (!LittleFS.exists(FILE_PATH)) {
    return;
  }

  File file = LittleFS.open(FILE_PATH, "r");

  if (!file) {
    Serial.println("File Open Failed!");
    return;
  }

  size_t fileSize = file.size();

  totalCards = fileSize / RECORD_SIZE;

  file.close();

}

// =====================================
// COUNT SAVED RECORDS
// =====================================

void countRecords() {

  if (!filesystemReady) {

    Serial.println("LittleFS Not Available!");
    return;

  }

  loadRecordCount();

  size_t fileSize = 0;
  size_t incompleteBytes = 0;

  if (LittleFS.exists(FILE_PATH)) {

    File file = LittleFS.open(FILE_PATH, "r");

    if (!file) {

      Serial.println("File Open Failed!");
      return;

    }

    fileSize = file.size();

    incompleteBytes = fileSize % RECORD_SIZE;

    file.close();

  }

  Serial.println("\n===== RECORD COUNT =====");

  Serial.print("Total Saved Records: ");
  Serial.println(totalCards);

  Serial.print("File Size: ");
  Serial.print(fileSize);
  Serial.println(" bytes");

  if (incompleteBytes > 0) {

    Serial.print("Incomplete Bytes: ");
    Serial.println(incompleteBytes);

    Serial.println("Warning: Last record may be incomplete.");

  }

}

// =====================================
// CONVERT UID TO HEX STRING
// =====================================

String uidToHex(AttendanceRecord &record) {

  String uid = "";

  if (record.uidLength == 0 ||
      record.uidLength > MAX_UID_LENGTH) {

    return uid;

  }

  for (int i = 0; i < record.uidLength; i++) {

    if (record.uid[i] < 0x10) {
      uid += "0";
    }

    uid += String(record.uid[i], HEX);

  }

  uid.toUpperCase();

  return uid;

}

// =====================================
// CONVERT UNIX TIMESTAMP TO ISO TIME
// =====================================

String timestampToISO(uint32_t timestamp) {

  time_t rawTime = (time_t)timestamp;

  struct tm timeInfo;

  if (gmtime_r(&rawTime, &timeInfo) == nullptr) {
    return "";
  }

  char buffer[25] = {0};

  strftime(
    buffer,
    sizeof(buffer),
    "%Y-%m-%dT%H:%M:%SZ",
    &timeInfo
  );

  return String(buffer);

}

// =====================================
// READ ONE BINARY RECORD
// =====================================

bool readRecord(File &file, AttendanceRecord &record) {

  if (file.available() < RECORD_SIZE) {
    return false;
  }

  size_t bytesRead = file.read(
    (uint8_t *)&record,
    sizeof(record)
  );

  if (bytesRead != RECORD_SIZE) {
    return false;
  }

  if (record.uidLength == 0 ||
      record.uidLength > MAX_UID_LENGTH) {

    return false;

  }

  return true;

}

// =====================================
// CONVERT BINARY RECORDS TO JSON
// =====================================

void convertToJSON() {

  if (!filesystemReady) {

    Serial.println("LittleFS Not Available!");
    return;

  }

  File file = LittleFS.open(FILE_PATH, "r");

  if (!file) {

    Serial.println("No Records Found!");
    return;

  }

  Serial.println("\n===== BINARY TO JSON =====");

  AttendanceRecord record;

  unsigned long index = 0;

  while (readRecord(file, record)) {

    index++;

    JsonDocument doc;

    doc["cardIdentifier"] = uidToHex(record);

    doc["punchOn"] = timestampToISO(record.timestamp);

    Serial.print("Record ");
    Serial.print(index);
    Serial.print(": ");

    serializeJson(doc, Serial);

    Serial.println();

  }

  if (file.size() % RECORD_SIZE != 0) {

    Serial.println("Warning: Incomplete record skipped!");

  }

  file.close();

}

// =====================================
// CLEAR ALL RECORDS
// =====================================

void clearRecords() {

  if (!filesystemReady) {

    Serial.println("LittleFS Not Available!");
    return;

  }

  if (!LittleFS.exists(FILE_PATH)) {

    totalCards = 0;

    Serial.println("No File to Delete!");
    return;

  }

  if (LittleFS.remove(FILE_PATH)) {

    totalCards = 0;

    Serial.println("All Records Deleted!");

    Serial.print("Total Saved Records: ");
    Serial.println(totalCards);

  } else {

    Serial.println("Delete Failed!");

  }

}

// =====================================
// GENERATE TEST RECORDS
// =====================================

void fillBacklog(unsigned long requestedRecords) {

  if (!filesystemReady) {

    Serial.println("LittleFS Not Available!");
    return;

  }

  Serial.println("\n===== BACKLOG TEST STARTED =====");

  File file = LittleFS.open(FILE_PATH, "a");

  if (!file) {

    Serial.println("File Open Failed!");
    return;

  }

  // Prevent appending after an incomplete record

  if (file.size() % RECORD_SIZE != 0) {

    Serial.println("Incomplete Existing Record!");
    file.close();
    return;

  }

  unsigned long saved = 0;

  unsigned long startTime = millis();

  for (unsigned long i = 0; i < requestedRecords; i++) {

    AttendanceRecord record = {};

    record.uidLength = 4;

    record.uid[0] = 0xAA;
    record.uid[1] = 0xBB;
    record.uid[2] = 0xCC;
    record.uid[3] = (uint8_t)(i & 0xFF);

    record.timestamp = TEST_TIMESTAMP + i;

    size_t written = file.write(
      (const uint8_t *)&record,
      sizeof(record)
    );

    if (written != RECORD_SIZE) {

      Serial.println("Write Failed or Storage Full!");
      break;

    }

    saved++;

    totalCards++;

    if (saved % 100 == 0) {
      file.flush();
    }

  }

  file.flush();
  file.close();

  unsigned long endTime = millis();

  Serial.println("\n===== BACKLOG TEST RESULT =====");

  Serial.print("Requested Records: ");
  Serial.println(requestedRecords);

  Serial.print("Successfully Written: ");
  Serial.println(saved);

  Serial.print("Total Saved Records: ");
  Serial.println(totalCards);

  Serial.print("Time Taken: ");
  Serial.print(endTime - startTime);
  Serial.println(" ms");

  Serial.print("Used Space: ");
  Serial.println(LittleFS.usedBytes());

  Serial.print("Free Space: ");
  Serial.println(LittleFS.totalBytes() - LittleFS.usedBytes());

}

// =====================================
// INITIALIZE PN532
// =====================================

void initializeNFC() {

  Serial.println("\nInitializing PN532...");

  nfc.begin();

  uint32_t version = nfc.getFirmwareVersion();

  if (!version) {

    Serial.println("PN532 Not Found!");

    nfcReady = false;

    return;

  }

  Serial.println("PN532 Detected Successfully!");

  Serial.print("Firmware Version: ");

  Serial.print((version >> 16) & 0xFF);

  Serial.print(".");

  Serial.println((version >> 8) & 0xFF);

  nfc.SAMConfig();

  nfcReady = true;

  Serial.println("Waiting for NFC Card...");

}

// =====================================
// CHECK NFC CARD
// =====================================

void checkNFCCard() {

  if (!nfcReady) {
    return;
  }

  uint8_t uid[10];

  uint8_t uidLength = 0;

  bool success = nfc.readPassiveTargetID(
    PN532_MIFARE_ISO14443A,
    uid,
    &uidLength,
    50
  );

  if (success) {

    if (!cardWasPresent) {

      Serial.println("\nNFC Card Detected!");

      Serial.print("UID: ");
      nfc.PrintHex(uid, uidLength);
      Serial.println();

      saveNFCCard(uid, uidLength);

      cardWasPresent = true;

    }

  } else {

    cardWasPresent = false;

  }

}

// =====================================
// SAVE NFC CARD TO LITTLEFS
// =====================================

void saveNFCCard(uint8_t *uid, uint8_t uidLength) {

  if (!filesystemReady) {

    Serial.println("LittleFS Not Available!");
    return;

  }

  if (uidLength == 0 || uidLength > MAX_UID_LENGTH) {

    Serial.println("Invalid UID Length!");
    return;

  }

  AttendanceRecord record = {};

  record.uidLength = uidLength;

  memcpy(record.uid, uid, uidLength);

  time_t now = time(nullptr);

  record.timestamp = (uint32_t)now;

  File file = LittleFS.open(FILE_PATH, "a");

  if (!file) {

    Serial.println("File Open Failed!");
    return;

  }

  // Do not append if previous record is incomplete

  if (file.size() % RECORD_SIZE != 0) {

    Serial.println("Incomplete Existing Record!");
    file.close();
    return;

  }

  size_t written = file.write(
    (const uint8_t *)&record,
    sizeof(record)
  );

  file.flush();

  file.close();

  if (written == RECORD_SIZE) {

    // Increment only after successful write

    totalCards++;

    Serial.println("Card Saved Successfully!");

    Serial.print("UID Length: ");
    Serial.println(uidLength);

    Serial.print("Record Size: ");
    Serial.println(RECORD_SIZE);

    Serial.print("Total Saved Records: ");
    Serial.println(totalCards);

  } else {

    Serial.println("Storage Write Failed!");

  }

}
