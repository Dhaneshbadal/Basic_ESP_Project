
from fastapi import FastAPI
from pydantic import BaseModel
from typing import List

app = FastAPI()


# ---------------- ATTENDANCE MODEL ----------------

class PunchCard(BaseModel):
    recordId: str
    cardIdentifier: str
    punchOn: str
    latitude: float
    longitude: float


class AttendancePayload(BaseModel):
    deviceIdentifier: str
    punchCards: List[PunchCard]


# ---------------- LOG MODEL ----------------

class ESP32Log(BaseModel):
    level: str
    tag: str
    message: str


# ---------------- ESP32 COMMANDS ----------------

led_command = "off"
log_command = ""


# ---------------- ATTENDANCE API ----------------

@app.post("/api/attendance")
async def receive_attendance(data: AttendancePayload):

    print("Device:", data.deviceIdentifier)

    for punch in data.punchCards:
        print("Record ID:", punch.recordId)
        print("Card UID:", punch.cardIdentifier)
        print("Punch Time:", punch.punchOn)
        print("Latitude:", punch.latitude)
        print("Longitude:", punch.longitude)

    return {
        "success": True,
        "message": "Attendance received successfully",
        "total": len(data.punchCards)
    }


# ---------------- ESP32 POLLING API ----------------

@app.get("/api/esp32/poll")
async def poll_esp32():

    global led_command, log_command

    response = {
        "led": led_command,
        "log_command": log_command
    }

    return response


# ---------------- ESP32 LOG API ----------------

@app.post("/api/esp32/logs")
async def receive_logs(data: ESP32Log):

    print(
        f"[{data.level}] [{data.tag}] {data.message}"
    )

    return {
        "success": True,
        "message": "Log received"
    }