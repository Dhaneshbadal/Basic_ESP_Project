
from fastapi import FastAPI
from pydantic import BaseModel, Field
from typing import List
from datetime import datetime, timezone
from zoneinfo import ZoneInfo
import sqlite3
import hashlib


app = FastAPI()

@app.middleware("http")
async def log_requests(request, call_next):
    print("========== REQUEST RECEIVED ==========")
    print("Method:", request.method)
    print("URL:", request.url)

    response = await call_next(request)

    print("Status:", response.status_code)
    print("======================================")

    return response

DATABASE = "attendance.db"

NEPAL_TZ = ZoneInfo("Asia/Kathmandu")


# ==============================
# DATABASE CONNECTION
# ==============================

def get_connection():

    return sqlite3.connect(DATABASE)


# ==============================
# DATABASE INITIALIZATION
# ==============================

def initialize_database():

    conn = get_connection()
    cursor = conn.cursor()

    cursor.execute("""
        CREATE TABLE IF NOT EXISTS attendance (
            recordId TEXT PRIMARY KEY,
            cardIdentifier TEXT NOT NULL,
            punchOn TEXT NOT NULL,
            latitude REAL,
            longitude REAL,
            deviceIdentifier TEXT,
            punchType TEXT NOT NULL DEFAULT 'PUNCH_IN',
            attendanceDate TEXT
        )
    """)

    # Existing database migration
    cursor.execute("PRAGMA table_info(attendance)")
    columns = [column[1] for column in cursor.fetchall()]

    if "punchType" not in columns:
        cursor.execute("""
            ALTER TABLE attendance
            ADD COLUMN punchType TEXT NOT NULL DEFAULT 'PUNCH_IN'
        """)

    if "attendanceDate" not in columns:
        cursor.execute("""
            ALTER TABLE attendance
            ADD COLUMN attendanceDate TEXT
        """)

    # Store configurable settings
    cursor.execute("""
        CREATE TABLE IF NOT EXISTS settings (
            settingName TEXT PRIMARY KEY,
            settingValue TEXT NOT NULL
        )
    """)

    cursor.execute("""
        INSERT OR IGNORE INTO settings
        (settingName, settingValue)
        VALUES ('minimum_interval_minutes', '240')
    """)

    conn.commit()
    conn.close()


initialize_database()


# ==============================
# DATA MODELS
# ==============================

class PunchCard(BaseModel):

    cardIdentifier: str
    punchOn: str
    latitude: float
    longitude: float


class AttendancePayload(BaseModel):

    deviceIdentifier: str
    punchCards: List[PunchCard]


class IntervalSettings(BaseModel):

    minutes: int = Field(ge=1, le=1440)


# ==============================
# TIME FUNCTIONS
# ==============================

def get_punch_datetime(punch_time):

    dt = datetime.fromisoformat(
        punch_time.replace("Z", "+00:00")
    )

    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)

    return dt.astimezone(NEPAL_TZ)


# ==============================
# GET MINIMUM INTERVAL
# ==============================

def get_minimum_interval():

    conn = get_connection()
    cursor = conn.cursor()

    cursor.execute("""
        SELECT settingValue
        FROM settings
        WHERE settingName = 'minimum_interval_minutes'
    """)

    result = cursor.fetchone()

    conn.close()

    return int(result[0])


# ==============================
# UPDATE INTERVAL SETTING
# ==============================

@app.get("/api/settings/punch-interval")
async def get_interval_setting():

    return {
        "minimumIntervalMinutes": get_minimum_interval()
    }


@app.put("/api/settings/punch-interval")
async def update_interval_setting(data: IntervalSettings):

    conn = get_connection()
    cursor = conn.cursor()

    cursor.execute("""
        UPDATE settings
        SET settingValue = ?
        WHERE settingName = 'minimum_interval_minutes'
    """, (str(data.minutes),))

    conn.commit()
    conn.close()

    return {
        "success": True,
        "message": "Punch interval updated",
        "minimumIntervalMinutes": data.minutes
    }


# ==============================
# GENERATE UNIQUE RECORD ID
# ==============================

def generate_record_id(device, card, punch_time):

    raw_data = f"{device}|{card}|{punch_time}"

    return hashlib.sha256(
        raw_data.encode()
    ).hexdigest()


# ==============================
# RECEIVE ATTENDANCE
# ==============================

@app.post("/api/attendance")
async def receive_attendance(data: AttendancePayload):

    conn = get_connection()
    cursor = conn.cursor()

    total_records = len(data.punchCards)

    saved_records = 0
    duplicate_records = 0
    rejected_records = 0

    minimum_interval = get_minimum_interval()

    print("\n========== ATTENDANCE RECEIVED ==========")
    print("Device:", data.deviceIdentifier)
    print("Minimum Interval:", minimum_interval, "minutes")

    # Process records in chronological order
    sorted_punches = sorted(
        data.punchCards,
        key=lambda punch: punch.punchOn
    )

    for punch in sorted_punches:

        try:

            # Convert timestamp to Nepal local time
            local_time = get_punch_datetime(punch.punchOn)

            attendance_date = local_time.strftime("%Y-%m-%d")
            attendance_time = local_time.strftime("%H:%M:%S")

            # Generate unique ID for this scan
            record_id = generate_record_id(
                data.deviceIdentifier,
                punch.cardIdentifier,
                punch.punchOn
            )

            # Check duplicate event
            cursor.execute("""
                SELECT 1 FROM attendance
                WHERE recordId = ?
            """, (record_id,))

            if cursor.fetchone():

                duplicate_records += 1

                print("\nDuplicate Event:", punch.cardIdentifier)
                print("Status: DUPLICATE")

                continue

            # Get latest attendance event for this card today
            cursor.execute("""
                SELECT punchOn, punchType
                FROM attendance
                WHERE cardIdentifier = ?
                AND attendanceDate = ?
                ORDER BY punchOn DESC
                LIMIT 1
            """, (
                punch.cardIdentifier,
                attendance_date
            ))

            last_record = cursor.fetchone()

            # ----------------------------------
            # FIRST SCAN OF THE DAY
            # ----------------------------------

            if last_record is None:

                punch_type = "PUNCH_IN"

            else:

                last_punch_time = get_punch_datetime(
                    last_record[0]
                )

                last_punch_type = last_record[1]

                # ----------------------------------
                # AFTER PUNCH IN
                # ----------------------------------

                if last_punch_type == "PUNCH_IN":

                    elapsed_seconds = (
                        local_time - last_punch_time
                    ).total_seconds()

                    elapsed_minutes = elapsed_seconds / 60

                    if elapsed_minutes < minimum_interval:

                        rejected_records += 1

                        print("\nCard:", punch.cardIdentifier)
                        print("Status: ALREADY PUNCH IN TODAY!. PUNCH OUT REJECTED BECAUSE MINIMUM INTERVAL NOT REACHED")
                        print("Remaining Minutes:",
                              round(minimum_interval - elapsed_minutes, 2))

                        continue

                    punch_type = "PUNCH_OUT"

                # ----------------------------------
                # AFTER PUNCH OUT
                # ----------------------------------

                else:

                    rejected_records += 1

                    print("\nCard:", punch.cardIdentifier)
                    print("Status: ALREADY PUNCHED OUT TODAY")

                    continue

            # ----------------------------------
            # SAVE ATTENDANCE
            # ----------------------------------

            cursor.execute("""
                INSERT INTO attendance (
                    recordId,
                    cardIdentifier,
                    punchOn,
                    latitude,
                    longitude,
                    deviceIdentifier,
                    punchType,
                    attendanceDate
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?)
            """, (
                record_id,
                punch.cardIdentifier,
                punch.punchOn,
                punch.latitude,
                punch.longitude,
                data.deviceIdentifier,
                punch_type,
                attendance_date
            ))

            saved_records += 1

            print("\nCard:", punch.cardIdentifier)
            print("Punch Type:", punch_type)
            print("Date:", attendance_date)
            print("Time:", attendance_time) 
            print("Status: SAVED")

        except (ValueError, TypeError) as error:

            rejected_records += 1

            print("\nInvalid Record:", punch.cardIdentifier)
            print("Error:", str(error))

    conn.commit()

    # Count all saved records
    cursor.execute("SELECT COUNT(*) FROM attendance")

    total_saved_records = cursor.fetchone()[0]

    conn.close()

    print("\n========== SUMMARY ==========")
    print("Total Received:", total_records)
    print("New Records Saved:", saved_records)
    print("Duplicates:", duplicate_records)
    print("Rejected:", rejected_records)
    print("Total Database Records:", total_saved_records)
    print("==============================")

    return {
        "success": True,
        "message": "Attendance processed successfully",
        "totalReceived": total_records,
        "savedRecords": saved_records,
        "duplicateRecords": duplicate_records,
        "rejectedRecords": rejected_records,
        "totalSavedRecords": total_saved_records
    }
