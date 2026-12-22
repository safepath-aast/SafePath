#include <Wire.h>
#include "safepath_model.h"

#define MPU_ADDR 0x68
#define SDA_PIN 21
#define SCL_PIN 22
// ring buffer (> 200-sample window)
#define RB 256
// wake the detector when |a| >= this (g)
#define TRIG_G 1.5f
#define LOG_CSV 0

float accBuf[RB][3], gyrBuf[RB][3];
float winA[SP_W][3], winG[SP_W][3];
float gyroBias[3] = {0, 0, 0};

uint32_t n = 0;
bool hasCand = false; 
uint32_t candIdx = 0; 
float candVal = 0;
uint32_t nextT, okReads = 0, failReads = 0;

void writeReg(uint8_t r, uint8_t v) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(r); Wire.write(v); Wire.endTransmission();
}

bool readRaw(int16_t raw[7]) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) 
    return false;
  if (Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)14) != 14) 
    return false;
  for (int i = 0; i < 7; i++) { 
    uint8_t hi = Wire.read(); 
    uint8_t lo = Wire.read(); 
    raw[i] = (int16_t)((hi << 8) | lo); 
  }
  return true;
}

// Convert to VZCrash frame: X forward, Y left, Z up (units: g and deg/s).
// Mount the board with its X arrow toward the car front and Z up, otherwise edit here.
bool readMPU(float a[3], float g[3], bool &clip) {
  int16_t raw[7];
  if (!readRaw(raw)) 
    return false;
  clip = false;
  for (int i = 0; i < 3; i++) {
    if (raw[i] == 32767 || raw[i] == -32768) 
      clip = true;
  }
  a[0] = raw[0] / 2048.0f; // +-16 g  
  a[1] = raw[1] / 2048.0f;  
  a[2] = raw[2] / 2048.0f;
  g[0] = raw[4] / 16.4f - gyroBias[0]; // +-2000 deg/s
  g[1] = raw[5] / 16.4f - gyroBias[1];
  g[2] = raw[6] / 16.4f - gyroBias[2];
  return true;
}

void onCrash(float prob) {
  // TODO (M4): send BLE frame to the phone -> starts the 10 s countdown
  Serial.printf(">>> CRASH DETECTED (prob %.3f)\n", prob);
}

void setup() {
  Serial.begin(115200);
  Wire.begin(SDA_PIN, SCL_PIN, 400000);
  writeReg(0x6B, 0x00); delay(100); // wake up
  writeReg(0x19, 9); // sample rate 1 kHz / (1+9) = 100 Hz
  writeReg(0x1A, 0x03); // DLPF ~44 Hz (anti-aliasing for 100 Hz)
  writeReg(0x1B, 0x18); // gyro  +-2000 deg/s
  writeReg(0x1C, 0x18); // accel +-16 g
  Wire.beginTransmission(MPU_ADDR); Wire.write(0x75); Wire.endTransmission(false);
  Wire.requestFrom((uint8_t)MPU_ADDR, (uint8_t)1);
  uint8_t who = Wire.read();
  Serial.printf("WHO_AM_I = 0x%02X\n", who);
  if (who == 0x70) 
    writeReg(0x1D, 0x03); // MPU6500-type chip: accel low-pass ~45 Hz (same as gyro)

  Serial.println("Keep the sensor still: calibrating gyro (2 s)...");
  int16_t raw[7]; 
  int cnt = 0; 
  double s[3] = {0, 0, 0};
  while (cnt < 200) { 
    if (readRaw(raw)) { 
      for (int k = 0; k < 3; k++) {
        s[k] += raw[4 + k] / 16.4; 
      }
      cnt++;
    } 
    delay(10);
  }
  for (int k = 0; k < 3; k++) {
    gyroBias[k] = s[k] / cnt;
  }
  Serial.printf("gyro bias: %.2f %.2f %.2f deg/s\n", gyroBias[0], gyroBias[1], gyroBias[2]);
  if (LOG_CSV) 
    Serial.println("t_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,clip");
  nextT = micros();
}

void loop() {
  if ((int32_t)(micros() - nextT) < 0) 
    return; // 100 Hz pacing
  nextT += 10000;

  float a[3], g[3]; 
  bool clip;
  if (!readMPU(a, g, clip)) { 
    failReads++; 
    return; 
  }
  okReads++;
  uint32_t k = n % RB;
  for (int j = 0; j < 3; j++) { 
    accBuf[k][j] = a[j]; 
    gyrBuf[k][j] = g[j]; 
  }
  float am = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);

  if (LOG_CSV) Serial.printf("%lu,%.4f,%.4f,%.4f,%.2f,%.2f,%.2f,%d\n",
                             (unsigned long)micros(), a[0], a[1], a[2], g[0], g[1], g[2], clip);

  // candidate = largest |a| above trigger, evaluate 1 s after it (peak at window index 100)
  if (n >= SP_PRE && am >= TRIG_G && (!hasCand || am > candVal)) { 
    hasCand = true; 
    candIdx = n; 
    candVal = am; 
  }
  if (hasCand && n == candIdx + (SP_W - SP_PRE - 1)) {
    for (int i = 0; i < SP_W; i++) {
      uint32_t src = (candIdx - SP_PRE + i) % RB;
      for (int j = 0; j < 3; j++) { 
        winA[i][j] = accBuf[src][j]; 
        winG[i][j] = gyrBuf[src][j]; 
      }
    }
    uint32_t t0 = micros(); 
    float prob;
    int crash = safepath_is_crash(winA, winG, &prob);
    uint32_t us = micros() - t0;
    Serial.printf("EVENT peak=%.2f g  prob=%.3f  crash=%d  inference=%lu us\n", candVal, prob, crash, (unsigned long)us);
    if (crash) 
      onCrash(prob);
    hasCand = false; 
    candVal = 0;
  }
  n++;
}