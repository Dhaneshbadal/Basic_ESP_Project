
#include <LittleFS.h>

String fileName;
String fileData;
String operation;
String newFileName;

bool fileSystemReady = false;


// ---------------- SETUP ----------------

void setup() {

    Serial.begin(115200);

    if (!LittleFS.begin(false)) {

        Serial.println("LittleFS Mount Failed!");

        return;
    }

    fileSystemReady = true;

    Serial.println("LittleFS Mounted Successfully!");

}


// ---------------- MAIN LOOP ----------------

void loop() {

    if (!fileSystemReady) {
        return;
    }

    Serial.println("\n========== LITTLEFS FILE MANAGER ==========");
    Serial.println("1. WRITE");
    Serial.println("2. READ");
    Serial.println("3. APPEND");
    Serial.println("4. DELETE");
    Serial.println("5. RENAME");
    Serial.println("6. SHOW DIRECTORY");
    Serial.println("===========================================");

    Serial.println("Choose Operation (1/2/3/4/5/6):");

    while (Serial.available() == 0) {
    }

    operation = Serial.readStringUntil('\n');
    operation.trim();


    // Check valid operation

    if (
        operation != "1" &&
        operation != "2" &&
        operation != "3" &&
        operation != "4" &&
        operation != "5" &&
        operation != "6"
    ) {

        Serial.println("Invalid Operation!");

        return;
    }


    // ---------------- SHOW DIRECTORY ----------------

    if (operation == "6") {

        Serial.println("\n========== FILE DIRECTORY ==========");

        File root = LittleFS.open("/");

        if (!root || !root.isDirectory()) {

            Serial.println("Directory Open Failed!");

            return;
        }

        File file = root.openNextFile();

        if (!file) {

            Serial.println("No Files Found!");

        }

        while (file) {

            Serial.print("File Name: ");
            Serial.println(file.name());

            Serial.print("File Size: ");
            Serial.print(file.size());
            Serial.println(" Bytes");

            Serial.println("--------------------------");

            file.close();

            file = root.openNextFile();
        }

        root.close();

        Serial.println("Directory Listing Completed!");

        return;
    }


    // Get File Name for Operations 1 to 5

    Serial.println("Enter File Name:");

    while (Serial.available() == 0) {
    }

    fileName = Serial.readStringUntil('\n');
    fileName.trim();

    if (
        fileName.length() == 0 ||
        fileName.indexOf('/') != -1 ||
        fileName.indexOf('\\') != -1
    ) {

        Serial.println("Invalid File Name!");

        return;
    }

    String filePath = "/" + fileName;


    // ---------------- WRITE OPERATION ----------------

    if (operation == "1") {

        Serial.println("Enter Data to Write:");

        while (Serial.available() == 0) {
        }

        fileData = Serial.readStringUntil('\n');
        fileData.trim();

        File file = LittleFS.open(filePath, "w");

        if (!file) {

            Serial.println("File Open Failed!");

            return;
        }

        file.println(fileData);

        file.close();

        Serial.println("Data Written Successfully!");

    }


    // ---------------- READ OPERATION ----------------

    else if (operation == "2") {

        if (!LittleFS.exists(filePath)) {

            Serial.println("File Does Not Exist!");

            return;
        }

        File file = LittleFS.open(filePath, "r");

        if (!file) {

            Serial.println("File Open Failed!");

            return;
        }

        Serial.println("\nFile Content:");
        Serial.println("--------------------------");

        while (file.available()) {

            Serial.write(file.read());

        }

        file.close();

        Serial.println("\n--------------------------");
        Serial.println("Reading Completed!");

    }


    // ---------------- APPEND OPERATION ----------------

    else if (operation == "3") {

        Serial.println("Enter Data to Append:");

        while (Serial.available() == 0) {
        }

        fileData = Serial.readStringUntil('\n');
        fileData.trim();

        File file = LittleFS.open(filePath, "a");

        if (!file) {

            Serial.println("File Open Failed!");

            return;
        }

        file.println(fileData);

        file.close();

        Serial.println("Data Appended Successfully!");

    }


    // ---------------- DELETE OPERATION ----------------

    else if (operation == "4") {

        if (!LittleFS.exists(filePath)) {

            Serial.println("File Does Not Exist!");

            return;
        }

        if (LittleFS.remove(filePath)) {

            Serial.println("File Deleted Successfully!");

        } else {

            Serial.println("File Delete Failed!");

        }

    }


    // ---------------- RENAME OPERATION ----------------

    else if (operation == "5") {

        if (!LittleFS.exists(filePath)) {

            Serial.println("File Does Not Exist!");

            return;
        }

        Serial.println("Enter New File Name:");

        while (Serial.available() == 0) {
        }

        newFileName = Serial.readStringUntil('\n');
        newFileName.trim();

        if (
            newFileName.length() == 0 ||
            newFileName.indexOf('/') != -1 ||
            newFileName.indexOf('\\') != -1
        ) {

            Serial.println("Invalid New File Name!");

            return;
        }

        String newFilePath = "/" + newFileName;

        if (LittleFS.exists(newFilePath)) {

            Serial.println("New File Name Already Exists!");

            return;
        }

        if (LittleFS.rename(filePath, newFilePath)) {

            Serial.println("File Renamed Successfully!");

        } else {

            Serial.println("File Rename Failed!");

        }

    }

}
