#include <Arduino.h>

// ── Timing Configuration (Customize Here) ────────────────────────────────────
const unsigned long ON_TIME    = 5000;  // ms — each config active duration (30s for 15000 samples @ 500sps)
const unsigned long OFF_TIME   = 5000;    // ms — control pin LOW duration between config switches (customize)

// ── ADC ───────────────────────────────────────────────────────────────────────
const int           BIOZI_PIN          = 34;
const unsigned long SAMPLE_INTERVAL_MS = 2;   // ~500 sps
unsigned long       lastSampleTime     = 0;

// ── AD9833 SPI Pins ───────────────────────────────────────────────────────────
const uint8_t PIN_FSYNC = 2;
const uint8_t PIN_SCLK  = 32;
const uint8_t PIN_SDIO  = 23;

const unsigned long MCLK_HZ = 25000000UL;   // 25 MHz master clock

// ── MUX Control Pins ──────────────────────────────────────────────────────────
const int mux1_s0 = 4;
const int mux1_s1 = 13;

const int mux2_s0 = 14;
const int mux2_s1 = 15;

const int mux3_s0 = 5;
const int mux3_s1 = 18;

const int mux4_s0 = 19;
const int mux4_s1 = 21;

// ── Control PIN (MUX Enable — goes LOW during config switch) ──────────────────
const int CONTROL_PIN = 26;   // GPIO 26 — connected to all 4 MUX enable pins

// ── Configuration Table ───────────────────────────────────────────────────────
struct Configuration
{
    uint8_t row1;
    uint8_t row2;
    uint8_t row3;
    uint8_t row4;
};

Configuration configs[] =
{
    {0, 0, 0, 0},   // Config 1 — Column 1
    {1, 1, 1, 1},   // Config 2 — Column 2
    {2, 2, 2, 2},   // Config 3 — Column 3
    {3, 3, 3, 3},   // Config 4 — Column 4
    {0, 1, 2, 3},   // Config 5 — Diagonal
    {3, 2, 1, 0},   // Config 6 — Off Diagonal
};

const int NUM_CONFIGS = sizeof(configs) / sizeof(configs[0]);

// ── State Machine ─────────────────────────────────────────────────────────────
enum State
{
    STATE_CONFIG_ON,    // Control PIN HIGH — config active — sampling
    STATE_CONFIG_OFF,   // Control PIN LOW  — MUX switching — no sampling
    STATE_LOCKED        // Best config received — locked permanently
};

State         currentState   = STATE_CONFIG_ON;
int           currentConfig  = 0;
int           bestConfig     = -1;     // -1 = not received yet
unsigned long previousMillis = 0;

// ── Function Declarations ─────────────────────────────────────────────────────
void setMux(uint8_t s0Pin, uint8_t s1Pin, uint8_t channel);
void applyConfiguration(Configuration cfg);
void disableAllMux();
void enableControl();
void disableControl();
void handleUartRx();
void setFrequency(float freqHz);
void writeControlWord(uint16_t word);
void writeFreqWord(uint16_t word);
void writeFrame(uint16_t word);

// ═════════════════════════════════════════════════════════════════════════════
void setup()
{
    Serial.begin(115200);

    // MUX select pins
    pinMode(mux1_s0, OUTPUT); pinMode(mux1_s1, OUTPUT);
    pinMode(mux2_s0, OUTPUT); pinMode(mux2_s1, OUTPUT);
    pinMode(mux3_s0, OUTPUT); pinMode(mux3_s1, OUTPUT);
    pinMode(mux4_s0, OUTPUT); pinMode(mux4_s1, OUTPUT);

    // Control pin
    pinMode(CONTROL_PIN, OUTPUT);
    enableControl();   // start HIGH — MUX enabled

    // AD9833 pins
    pinMode(PIN_FSYNC, OUTPUT);
    pinMode(PIN_SCLK,  OUTPUT);
    pinMode(PIN_SDIO,  OUTPUT);
    digitalWrite(PIN_FSYNC, HIGH);
    digitalWrite(PIN_SCLK,  HIGH);
    digitalWrite(PIN_SDIO,  LOW);

    // ADC
    pinMode(BIOZI_PIN, INPUT);

    delay(10);

    // Apply first config
    applyConfiguration(configs[currentConfig]);
    previousMillis = millis();

    // Start AD9833 at 50 Hz
    setFrequency(50.0f);

    Serial.println("Started");
    Serial.print("ON_TIME  = "); Serial.print(ON_TIME);  Serial.println(" ms");
    Serial.print("OFF_TIME = "); Serial.print(OFF_TIME); Serial.println(" ms");
    Serial.println("Waiting for BEST:<cfg> from PC after all 6 configs complete.");
}

// ═════════════════════════════════════════════════════════════════════════════
void loop()
{
    unsigned long now = millis();

    // Always check UART RX (handles both frequency cmd and BEST:<cfg>)
    handleUartRx();

    // ── STATE: LOCKED — stay on best config forever ───────────────────────────
    if (currentState == STATE_LOCKED)
    {
        // Sample and send continuously on best config
        if (now - lastSampleTime >= SAMPLE_INTERVAL_MS)
        {
            lastSampleTime = now;
            int biozi = analogRead(BIOZI_PIN);
            Serial.print(bestConfig);
            Serial.print(",");
            Serial.print(now);
            Serial.print(",");
            Serial.println(biozi);
        }
        return;   // skip rest of loop
    }

    // ── STATE: CONFIG ON — control pin HIGH — sampling active ─────────────────
    if (currentState == STATE_CONFIG_ON)
    {
        // Send ADC samples
        if (now - lastSampleTime >= SAMPLE_INTERVAL_MS)
        {
            lastSampleTime = now;
            int biozi = analogRead(BIOZI_PIN);
            Serial.print(currentConfig + 1);
            Serial.print(",");
            Serial.print(now);
            Serial.print(",");
            Serial.println(biozi);
        }

        // Check if ON_TIME elapsed
        if (now - previousMillis >= ON_TIME)
        {
            // ── Transition: ON → OFF ──────────────────────────────────────────
            disableControl();          // GPIO 26 → LOW  (disables all 4 MUX)
            disableAllMux();           // all MUX select lines → LOW

            currentState   = STATE_CONFIG_OFF;
            previousMillis = now;

            Serial.print("Config ");
            Serial.print(currentConfig + 1);
            Serial.println(" OFF — switching …");
        }
    }

    // ── STATE: CONFIG OFF — control pin LOW — waiting before next config ───────
    else if (currentState == STATE_CONFIG_OFF)
    {
        // Do NOT sample during OFF period — MUX is switching

        if (now - previousMillis >= OFF_TIME)
        {
            // Advance to next config
            currentConfig++;
            if (currentConfig >= NUM_CONFIGS)
            {
                currentConfig = 0;
            }

            // Check if this is the best config we should lock to
            if (bestConfig != -1 && (currentConfig + 1) == bestConfig)
            {
                applyConfiguration(configs[currentConfig]);
                enableControl();       // GPIO 26 → HIGH

                currentState = STATE_LOCKED;
                previousMillis = now;

                Serial.print("★ Locked to Best Config: ");
                Serial.println(bestConfig);
                return;
            }

            // Otherwise apply next config and continue looping
            applyConfiguration(configs[currentConfig]);
            enableControl();           // GPIO 26 → HIGH

            currentState   = STATE_CONFIG_ON;
            previousMillis = now;

            Serial.print("Config ");
            Serial.print(currentConfig + 1);
            Serial.println(" ON");
        }
    }
}

// ═════════════════════════════════════════════════════════════════════════════
//  UART RX — handles two commands:
//    1. "BEST:<cfg>"   e.g. "BEST:3"   → store best config, lock when reached
//    2. "<frequency>"  e.g. "50"       → update AD9833 frequency
// ═════════════════════════════════════════════════════════════════════════════
void handleUartRx()
{
    if (!Serial.available()) return;

    String s = Serial.readStringUntil('\n');
    s.trim();
    if (s.length() == 0) return;

    // ── Check for BEST:<cfg> ──────────────────────────────────────────────────
    if (s.startsWith("BEST:"))
    {
        int cfg = s.substring(5).toInt();   // extract number after "BEST:"
        if (cfg >= 1 && cfg <= NUM_CONFIGS)
        {
            bestConfig = cfg;
            Serial.print("[RX] Best config received: ");
            Serial.println(bestConfig);
            Serial.println("[RX] Will lock when current loop reaches this config.");
        }
        else
        {
            Serial.println("[RX] Invalid config number in BEST command.");
        }
        return;
    }

    // ── Otherwise treat as frequency command ──────────────────────────────────
    float f = s.toFloat();
    if (f > 0.0f && f < (MCLK_HZ / 2.0f))
    {
        setFrequency(f);
    }
    else
    {
        Serial.println("Invalid input. Send 'BEST:<1-6>' or a frequency in Hz.");
    }
}

// ═════════════════════════════════════════════════════════════════════════════
//  MUX Helpers
// ═════════════════════════════════════════════════════════════════════════════
void setMux(uint8_t s0Pin, uint8_t s1Pin, uint8_t channel)
{
    digitalWrite(s0Pin, channel & 0x01);
    digitalWrite(s1Pin, (channel >> 1) & 0x01);
}

void applyConfiguration(Configuration cfg)
{
    setMux(mux1_s0, mux1_s1, cfg.row1);
    setMux(mux2_s0, mux2_s1, cfg.row2);
    setMux(mux3_s0, mux3_s1, cfg.row3);
    setMux(mux4_s0, mux4_s1, cfg.row4);
}

void disableAllMux()
{
    digitalWrite(mux1_s0, LOW); digitalWrite(mux1_s1, LOW);
    digitalWrite(mux2_s0, LOW); digitalWrite(mux2_s1, LOW);
    digitalWrite(mux3_s0, LOW); digitalWrite(mux3_s1, LOW);
    digitalWrite(mux4_s0, LOW); digitalWrite(mux4_s1, LOW);
}

void enableControl()  { digitalWrite(CONTROL_PIN, HIGH); }
void disableControl() { digitalWrite(CONTROL_PIN, LOW);  }

// ═════════════════════════════════════════════════════════════════════════════
//  AD9833 Driver
// ═════════════════════════════════════════════════════════════════════════════
void setFrequency(float freqHz)
{
    const double FRAC   = (double(1UL << 28) / double(MCLK_HZ));
    uint32_t freqReg    = (uint32_t)round(freqHz * FRAC);
    freqReg            &= 0x0FFFFFFFUL;

    uint16_t lsb14          = freqReg & 0x3FFF;
    uint16_t msb14          = (freqReg >> 14) & 0x3FFF;
    uint16_t freq0_lsb_word = 0x4000 | lsb14;
    uint16_t freq0_msb_word = 0x4000 | msb14;

    writeControlWord(0x2100);
    delayMicroseconds(5);
    writeFreqWord(freq0_lsb_word);
    writeFreqWord(freq0_msb_word);
    delayMicroseconds(5);
    writeControlWord(0x2000);
    delay(1);

    Serial.print("Frequency set: ");
    Serial.print(freqHz, 2);
    Serial.println(" Hz");
}

void writeControlWord(uint16_t word) { writeFrame(word); }
void writeFreqWord(uint16_t word)    { writeFrame(word); }

void writeFrame(uint16_t word)
{
    digitalWrite(PIN_SCLK,  HIGH);
    delayMicroseconds(1);
    digitalWrite(PIN_FSYNC, LOW);
    delayMicroseconds(1);

    for (int bit = 15; bit >= 0; --bit)
    {
        digitalWrite(PIN_SDIO, ((word >> bit) & 1) ? HIGH : LOW);
        delayMicroseconds(1);
        digitalWrite(PIN_SCLK, LOW);
        delayMicroseconds(1);
        digitalWrite(PIN_SCLK, HIGH);
        delayMicroseconds(1);
    }

    digitalWrite(PIN_FSYNC, HIGH);
    delayMicroseconds(1);
}
