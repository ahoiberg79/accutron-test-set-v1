
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_ADS1X15.h>

// Accutron Test Set MK I
// MK II measurement and filtering port
// Experimental shop firmware
// MK I hardware: SSD1306 OLED, output voltage on ADS A2
// High current: alternate uA / H
// 100k bleed resistor upstream of sense resistor:
// No pulldown current subtraction required.

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
Adafruit_ADS1115 ads;

// MK I PCB ADS1115 channel mapping
const uint8_t CH_SENSE_LO = 0;
const uint8_t CH_SENSE_HI = 1;
const uint8_t CH_OUTPUT = 2;

// Hardware values
const float senseResistor_ohms = 1000.0;

// ADC conversion factors
const float ADS_VOLTS_PER_COUNT = 0.000125;
const float ADS_DIFF_VOLTS_PER_COUNT = 0.0000078125;

// -----------------------------
// Current measurement settings
// -----------------------------

const int currentBlockSamples = 32;
const int currentBufferSize = 8;

float currentBuffer[currentBufferSize];
int currentBufferIndex = 0;
int currentBufferCount = 0;

const float currentDisplaySmoothing = 0.12;

float displayedCurrent_uA = 0.0;
float filteredCurrent_uA = 0.0;

// Reject isolated current jumps
const float currentJumpThreshold_uA = 5.0;
const int requiredJumpPersistence = 3;

int jumpPersistenceCounter = 0;
float pendingJumpCurrent_uA = 0.0;

// High current warning
const float highCurrentThreshold_uA = 12.0;
const int highCurrentPersistenceBlocks = 4;

int highCurrentCounter = 0;
bool highCurrentFlag = false;

// -----------------------------
// Voltage movement detection
// -----------------------------

const float voltageMoveThreshold = 0.025;
const int voltageMoveConfirmCount = 3;
const unsigned long currentReacquire_ms = 500;

const float outputOffThreshold_V = 0.10;

float previousVoltage = 0.0;
float stableVoltageReference = 0.0;

int voltageMoveCounter = 0;
bool voltageMovementSuspected = false;

unsigned long lastVoltageMove_ms = 0;
bool currentDisplayValid = false;

// -----------------------------
// Function declarations
// -----------------------------

float readOutputVoltage();
float readCurrentBlock_uA();
void resetCurrentFilter(float seedCurrent_uA);
void clearCurrentFilter();
float averageCurrentBuffer();
float processCurrentForDisplay(float rawCurrent_uA);
void updateHighCurrentFlag(float rawCurrent_uA);

void drawDisplay(float terminalVoltage,
                 float current_uA,
                 bool showCurrent);

void printDebug(float vOutput,
                float rawCurrent_uA,
                float filteredCurrent_uA,
                bool showCurrent);

// -----------------------------
// Setup
// -----------------------------

void setup() {
  Serial.begin(115200);

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    while (true);
  }

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  if (!ads.begin()) {
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.println("ADS1115 FAIL");
    display.display();
    while (true);
  }

  ads.setGain(GAIN_ONE);
  ads.setDataRate(RATE_ADS1115_128SPS);

  stableVoltageReference = 0.0;
  previousVoltage = 0.0;
  lastVoltageMove_ms = millis();

  display.clearDisplay();
  display.display();
}

// -----------------------------
// Main loop
// -----------------------------

void loop() {

  // Read output voltage
  float terminalVoltage = readOutputVoltage();

  bool outputOff =
    terminalVoltage < outputOffThreshold_V;

  if (outputOff) {

    lastVoltageMove_ms = millis();
    currentDisplayValid = false;
    clearCurrentFilter();

    stableVoltageReference = terminalVoltage;
    voltageMoveCounter = 0;
    voltageMovementSuspected = false;

  } else {

    float voltageChangeFromStable =
      fabs(terminalVoltage - stableVoltageReference);

    if (voltageChangeFromStable > voltageMoveThreshold) {

      voltageMoveCounter++;

      if (voltageMoveCounter >= voltageMoveConfirmCount) {

        voltageMovementSuspected = true;
        lastVoltageMove_ms = millis();
        currentDisplayValid = false;
        clearCurrentFilter();

        stableVoltageReference = terminalVoltage;
        voltageMoveCounter = 0;

      } else {
        voltageMovementSuspected = false;
      }

    } else {

      stableVoltageReference =
        (stableVoltageReference * 0.95) +
        (terminalVoltage * 0.05);

      voltageMoveCounter = 0;
      voltageMovementSuspected = false;
    }
  }

  previousVoltage = terminalVoltage;

  // Differential current measurement
  float rawCurrent_uA = readCurrentBlock_uA();

  bool voltageRecentlyMoved =
    (millis() - lastVoltageMove_ms) <
    currentReacquire_ms;

  bool showCurrent =
    !voltageRecentlyMoved &&
    !outputOff &&
    !voltageMovementSuspected;

  if (!showCurrent) {

    currentDisplayValid = false;
    clearCurrentFilter();

  } else {

    if (!currentDisplayValid) {

      resetCurrentFilter(rawCurrent_uA);

      displayedCurrent_uA = rawCurrent_uA;
      filteredCurrent_uA = rawCurrent_uA;

      currentDisplayValid = true;

    } else {

      filteredCurrent_uA =
        processCurrentForDisplay(rawCurrent_uA);

      displayedCurrent_uA =
        (displayedCurrent_uA *
        (1.0 - currentDisplaySmoothing)) +
        (filteredCurrent_uA *
        currentDisplaySmoothing);
    }

    updateHighCurrentFlag(rawCurrent_uA);
  }

  drawDisplay(
    terminalVoltage,
    displayedCurrent_uA,
    showCurrent
  );

  printDebug(
    terminalVoltage,
    rawCurrent_uA,
    filteredCurrent_uA,
    showCurrent
  );

  delay(100);
}

// -----------------------------
// Output voltage measurement
// -----------------------------

float readOutputVoltage() {

  ads.setGain(GAIN_ONE);

  // Discard first conversion after gain change
  ads.readADC_SingleEnded(CH_OUTPUT);
  delay(5);

  const int samples = 8;
  long sum = 0;

  for (int i = 0; i < samples; i++) {
    sum += ads.readADC_SingleEnded(CH_OUTPUT);
    delay(1);
  }

  float rawAverage = sum / (float)samples;

  float voltage =
    rawAverage * ADS_VOLTS_PER_COUNT;

  if (voltage < 0.0) {
    voltage = 0.0;
  }

  return voltage;
}

// -----------------------------
// Differential current measurement
// -----------------------------

float readCurrentBlock_uA() {

  ads.setGain(GAIN_SIXTEEN);

  // A0 minus A1 produces negative counts
  // for normal forward current flow.
  // Discard first conversion after gain change.
  ads.readADC_Differential_0_1();
  delay(5);

  long differentialSum = 0;

  for (int i = 0; i < currentBlockSamples; i++) {

    differentialSum +=
      ads.readADC_Differential_0_1();

    delay(1);
  }

  float averageCounts =
    differentialSum / (float)currentBlockSamples;

  float senseVoltage_V =
    -averageCounts * ADS_DIFF_VOLTS_PER_COUNT;

  float current_uA =
    (senseVoltage_V / senseResistor_ohms) *
    1000000.0;

  // Restore gain for voltage measurement
  ads.setGain(GAIN_ONE);

  // No output pulldown correction for MK I.
  // Bleed resistor is upstream of current sense.

  if (current_uA < 0.0) {
    current_uA = 0.0;
  }

  return current_uA;
}

// -----------------------------
// Reset current filter
// -----------------------------

void resetCurrentFilter(float seedCurrent_uA) {

  currentBufferIndex = 0;
  currentBufferCount = currentBufferSize;

  for (int i = 0; i < currentBufferSize; i++) {
    currentBuffer[i] = seedCurrent_uA;
  }

  filteredCurrent_uA = seedCurrent_uA;
  displayedCurrent_uA = seedCurrent_uA;

  jumpPersistenceCounter = 0;
  pendingJumpCurrent_uA = seedCurrent_uA;

  highCurrentCounter = 0;
  highCurrentFlag = false;
}

// -----------------------------
// Clear current filter
// -----------------------------

void clearCurrentFilter() {

  currentBufferIndex = 0;
  currentBufferCount = 0;

  filteredCurrent_uA = 0.0;
  displayedCurrent_uA = 0.0;

  jumpPersistenceCounter = 0;
  pendingJumpCurrent_uA = 0.0;

  highCurrentCounter = 0;
  highCurrentFlag = false;
}

// -----------------------------
// Average current buffer
// -----------------------------

float averageCurrentBuffer() {

  if (currentBufferCount <= 0) {
    return 0.0;
  }

  float sum = 0.0;

  for (int i = 0; i < currentBufferCount; i++) {
    sum += currentBuffer[i];
  }

  return sum / (float)currentBufferCount;
}

// -----------------------------
// Current processing
// -----------------------------

float processCurrentForDisplay(float rawCurrent_uA) {

  float currentAverage = averageCurrentBuffer();

  float difference =
    fabs(rawCurrent_uA - currentAverage);

  if (currentBufferCount >= currentBufferSize &&
      difference > currentJumpThreshold_uA) {

    if (jumpPersistenceCounter == 0) {

      pendingJumpCurrent_uA = rawCurrent_uA;
      jumpPersistenceCounter = 1;

      return currentAverage;
    }

    if (fabs(rawCurrent_uA - pendingJumpCurrent_uA)
        <= currentJumpThreshold_uA) {

      jumpPersistenceCounter++;

    } else {

      pendingJumpCurrent_uA = rawCurrent_uA;
      jumpPersistenceCounter = 1;
    }

    if (jumpPersistenceCounter < requiredJumpPersistence) {
      return currentAverage;
    }

    resetCurrentFilter(rawCurrent_uA);
    return rawCurrent_uA;
  }

  jumpPersistenceCounter = 0;

  currentBuffer[currentBufferIndex] = rawCurrent_uA;

  currentBufferIndex =
    (currentBufferIndex + 1) % currentBufferSize;

  if (currentBufferCount < currentBufferSize) {
    currentBufferCount++;
  }

  return averageCurrentBuffer();
}

// -----------------------------
// High current flag
// -----------------------------

void updateHighCurrentFlag(float rawCurrent_uA) {

  if (rawCurrent_uA >= highCurrentThreshold_uA) {
    highCurrentCounter++;
  } else {
    highCurrentCounter = 0;
    highCurrentFlag = false;
  }

  if (highCurrentCounter >= highCurrentPersistenceBlocks) {
    highCurrentFlag = true;
  }
}

// -----------------------------
// OLED display
// -----------------------------

void drawDisplay(float terminalVoltage,
                 float current_uA,
                 bool showCurrent) {

  char voltageText[8];
  char currentText[8];

  dtostrf(terminalVoltage, 5, 2, voltageText);
  dtostrf(current_uA, 4, 1, currentText);

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(3);

  // Voltage
  display.setCursor(3, 11);
  display.print(voltageText);

  display.setCursor(104, 11);
  display.print("V");

  // Current
  display.setCursor(4, 39);

  if (!showCurrent) {
    display.print("--.-");
  } else {
    display.print(currentText);
  }

  // Alternate uA and H every second
  // Numeric current remains visible.
  display.setCursor(88, 39);

  if (showCurrent &&
      highCurrentFlag &&
      (millis() / 1000UL) % 2UL == 1UL) {

    display.print("H");

  } else {
    display.print("uA");
  }

  display.display();
}

// -----------------------------
// Serial diagnostics
// -----------------------------

void printDebug(float vOutput,
                float rawCurrent_uA,
                float filteredCurrent_uA,
                bool showCurrent) {

  Serial.print("A2=");
  Serial.print(vOutput, 4);

  Serial.print(" V  RAW=");
  Serial.print(rawCurrent_uA, 2);

  Serial.print(" uA  FILT=");
  Serial.print(filteredCurrent_uA, 2);

  Serial.print(" uA  DISP=");
  Serial.print(displayedCurrent_uA, 2);

  Serial.print(" uA  SHOW=");
  Serial.print(showCurrent ? "YES" : "NO");

  Serial.print("  H=");
  Serial.println(highCurrentFlag ? "YES" : "NO");
}
