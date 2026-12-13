
from fastapi import FastAPI
from pydantic import BaseModel
from typing import List
import sqlite3

app = FastAPI()

DATABASE = "attendance1.db"


# ==============================
# DATABASE INITIALIZATION
# ==============================

def initialize_database():

    conn = sqlite3.connect(DATABASE)
    cursor = conn.cursor()

    cursor.execute("""
        CREATE TABLE IF NOT EXISTS attendance (
            recordId TEXT PRIMARY KEY,
            cardIdentifier TEXT NOT NULL,
            punchOn TEXT NOT NULL,
            latitude REAL,
            longitude REAL,
            deviceIdentifier TEXT
        )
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


# ==============================
# RECEIVE ATTENDANCE
# ==============================

@app.post("/api/attendance")
async def receive_attendance(data: AttendancePayload):

    conn = sqlite3.connect(DATABASE)
    cursor = conn.cursor()

    total_records = len(data.punchCards)
    saved_records = 0
    duplicate_records = 0

    print("\n========== ATTENDANCE RECEIVED ==========")
    print("Device:", data.deviceIdentifier)

    for punch in data.punchCards:

        # Check whether this card UID already exists
        cursor.execute(
            "SELECT 1 FROM attendance WHERE cardIdentifier = ? LIMIT 1",
            (punch.cardIdentifier,)
        )

        existing_card = cursor.fetchone()

        if existing_card:
            duplicate_records += 1

            print("\nDuplicate Card:", punch.cardIdentifier)
            print("Status: NOT SAVED")

            continue

        # Save only new card UID
        cursor.execute("""
            INSERT INTO attendance (
                cardIdentifier,
                punchOn,
                latitude,
                longitude,
                deviceIdentifier
            )
            VALUES ( ?, ?, ?, ?, ?)
        """, (
            punch.cardIdentifier,
            punch.punchOn,
            punch.latitude,
            punch.longitude,
            data.deviceIdentifier
        ))

        saved_records += 1

        print("\nNew Card:", punch.cardIdentifier)
        print("Status: SAVED")

    conn.commit()
        # Count all records saved in database
    cursor.execute("SELECT COUNT(*) FROM attendance")
    total_saved_records = cursor.fetchone()[0]

    conn.close()

    print("\n========== SUMMARY ==========")
    print("Total Received:", total_records)
    print("New Records Saved:", saved_records)
    print("Duplicates Rejected:", duplicate_records)
    print("Total Records Saved:", total_saved_records)
    print("==============================")

    return {
        "success": True,
        "message": "Attendance processed successfully",
        "totalReceived": total_records,
        "savedRecords": saved_records,
        "duplicateRecords": duplicate_records,
        "totalSavedRecords": total_saved_records
    }
