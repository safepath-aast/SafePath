// SafePath_Replay - demo firmware based on SafePath_Detector v1.1 (same detector, same threshold 0.633, trigger 1.5 g)
// Live mode: reads the IMU at 100 Hz exactly as v1.1.
// Replay mode: type 1, 2 or 3 in the Serial Monitor (115200 baud). The chosen VZCrash test window is fed into the
// SAME ring buffer at 100 Hz instead of the IMU, so trigger, peak alignment and timing run as they do live.
//   1 = normal driving   2 = near-miss   3 = crash   4 = crash + LABELED airbag flag (shows the Urgent route; replay only)
// Windows were chosen by a fixed rule (median forest probability per class, test split) - see replay_data.h.
// A crash decision from the detector is a SUSPECTED candidate. Urgent appears only with the labeled flag (key 4).

#include <Wire.h>
#include "safepath_model.h"
#include "replay_data.h"

#define FW_VERSION "SafePath_Replay (detector v1.1, model 2c8853bc)"
#define MPU_ADDR 0x68
#define SDA_PIN  21
#define SCL_PIN  22
#define RB       256
#define TRIG_G   1.5f
#define LOG_CSV  0
#define LEAD_IN  50          // samples of the window's first value before the window (0.5 s)
#define TRAIL    50          // samples of the window's last value after the window (0.5 s)

float accBuf[RB][3], gyrBuf[RB][3];
float winA[SP_W][3], winG[SP_W][3];
float gyroBias[3] = {0, 0, 0};
uint32_t n = 0;
bool hasCand = false; uint32_t candIdx = 0; float candVal = 0;
uint32_t nextT, okReads = 0, failReads = 0;

int replayIdx = -1;          // -1 = live; 0..2 = replay window
int replayPos = 0;           // position in lead-in + window + trail
bool airbagFlag = false;     // labeled flag for the Urgent demo (key 4)

void writeReg(uint8_t r, uint8_t v) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(r); Wire.write(v); Wire.endTransmission();
}

bool readRaw(int16_t raw[7]) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)14) != 14) return false;
  for (int i = 0; i < 7; i++) { uint8_t hi = Wire.read(); uint8_t lo = Wire.read(); raw[i] = (int16_t)((hi << 8) | lo); }
  return true;
}

bool readMPU(float a[3], float g[3], bool &clip) {
  int16_t raw[7];
  if (!readRaw(raw)) return false;
  clip = false;
  for (int i = 0; i < 3; i++) if (raw[i] == 32767 || raw[i] == -32768) clip = true;
  a[0] = raw[0] / 2048.0f;  a[1] = raw[1] / 2048.0f;  a[2] = raw[2] / 2048.0f;
  g[0] = raw[4] / 16.4f - gyroBias[0];
  g[1] = raw[5] / 16.4f - gyroBias[1];
  g[2] = raw[6] / 16.4f - gyroBias[2];
  return true;
}

// Next replay sample: lead-in (first value), the 200-sample window, trail (last value)
bool replaySample(float a[3], float g[3]) {
  int total = LEAD_IN + REPLAY_LEN + TRAIL;
  if (replayPos >= total) return false;
  int k = replayPos - LEAD_IN;
  if (k < 0) k = 0;
  if (k >= REPLAY_LEN) k = REPLAY_LEN - 1;
  for (int j = 0; j < 3; j++) { a[j] = REPLAY_ACC[replayIdx][k][j]; g[j] = REPLAY_GYR[replayIdx][k][j]; }
  replayPos++;
  return true;
}

void onCrash(float prob) {
  // TODO (M4): send the BLE frame to the phone here.
  if (airbagFlag) Serial.printf(">>> URGENT candidate (prob %.3f) - LABELED airbag flag, replay only\n", prob);
  else            Serial.printf(">>> SUSPECTED crash candidate (prob %.3f) -> phone: 10 s countdown, then verification call\n", prob);
}

void startReplay(int idx, bool airbag) {
  replayIdx = idx; replayPos = 0; airbagFlag = airbag;
  hasCand = false; candVal = 0;
  Serial.printf("\nREPLAY start: %s (VZCrash test event %ld)%s\n", REPLAY_NAME[idx], REPLAY_EVENT_ID[idx],
                airbag ? " + labeled airbag flag" : "");
}

void setup() {
  Serial.begin(115200);
  Wire.begin(SDA_PIN, SCL_PIN, 400000);
  writeReg(0x6B, 0x00); delay(100);
  writeReg(0x19, 9);
  writeReg(0x1A, 0x03);
  writeReg(0x1B, 0x18);
  writeReg(0x1C, 0x18);
  Wire.beginTransmission(MPU_ADDR); Wire.write(0x75); Wire.endTransmission(false);
  Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)1);
  uint8_t who = Wire.read();
  Serial.printf("%s\nWHO_AM_I = 0x%02X\n", FW_VERSION, who);
  if (who == 0x70) writeReg(0x1D, 0x03);

  Serial.println("Keep the sensor still: calibrating gyro (2 s)...");
  int16_t raw[7]; int cnt = 0; double s[3] = {0, 0, 0};
  while (cnt < 200) { if (readRaw(raw)) { for (int k = 0; k < 3; k++) s[k] += raw[4 + k] / 16.4; cnt++; } delay(10); }
  for (int k = 0; k < 3; k++) gyroBias[k] = s[k] / cnt;
  Serial.printf("gyro bias: %.2f %.2f %.2f deg/s\n", gyroBias[0], gyroBias[1], gyroBias[2]);
  Serial.println("Live mode. Type 1 = normal, 2 = near-miss, 3 = crash, 4 = crash + labeled airbag flag.");
  nextT = micros();
}

void loop() {
  if (Serial.available()) {
    char c = Serial.read();
    if (replayIdx < 0) {
      if (c == '1') startReplay(0, false);
      else if (c == '2') startReplay(1, false);
      else if (c == '3') startReplay(2, false);
      else if (c == '4') startReplay(2, true);
    }
  }

  if ((int32_t)(micros() - nextT) < 0) return;
  nextT += 10000;

  float a[3], g[3]; bool clip = false;
  if (replayIdx >= 0) {
    if (!replaySample(a, g)) {
      Serial.println("REPLAY end - back to live sensor\n");
      replayIdx = -1; airbagFlag = false; hasCand = false; candVal = 0;
      return;
    }
    float dummyA[3], dummyG[3]; bool dc;
    readMPU(dummyA, dummyG, dc);            // keep the sensor read so the loop timing matches live mode
  } else {
    if (!readMPU(a, g, clip)) { failReads++; return; }
  }
  okReads++;

  uint32_t k = n % RB;
  for (int j = 0; j < 3; j++) { accBuf[k][j] = a[j]; gyrBuf[k][j] = g[j]; }
  float am = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);

  if (LOG_CSV) Serial.printf("%lu,%.4f,%.4f,%.4f,%.2f,%.2f,%.2f,%d\n",
                             (unsigned long)micros(), a[0], a[1], a[2], g[0], g[1], g[2], clip);

  if (n >= SP_PRE && am >= TRIG_G && (!hasCand || am > candVal)) { hasCand = true; candIdx = n; candVal = am; }
  if (hasCand && n == candIdx + (SP_W - SP_PRE - 1)) {
    for (int i = 0; i < SP_W; i++) {
      uint32_t src = (candIdx - SP_PRE + i) % RB;
      for (int j = 0; j < 3; j++) { winA[i][j] = accBuf[src][j]; winG[i][j] = gyrBuf[src][j]; }
    }
    uint32_t t0 = micros(); float prob;
    int crash = safepath_is_crash(winA, winG, &prob);
    uint32_t us = micros() - t0;
    Serial.printf("EVENT%s peak=%.2f g  prob=%.3f  crash=%d  inference=%lu us\n",
                  replayIdx >= 0 ? " [replay]" : "", candVal, prob, crash, (unsigned long)us);
    if (crash) onCrash(prob);
    hasCand = false; candVal = 0;
  }
  n++;
}
