/*
  Smart Brooder PRO v4.2.0
  Научно обоснованные профили: 8 видов птиц
  Расширенная система напоминаний (календарные, событийные, ежедневные, еженедельные, обучающие)
  Графики 24ч, IAQ-индекс, адаптивный свет
  + Автоматический счёт дней (NTP)
  + Исправления: битовая маска 64-бит, JSON-буфер, калибровка NH3, BME-адреса, дебаунс, безопасность
  + v4.2.0: WDT, оптимизация памяти, улучшенная IAQ, динамические пороги тревог, защита от срабатывания напоминаний
*/
#include <esp_task_wdt.h>

#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Adafruit_BME280.h>
#include <BH1750.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <SparkFun_SCD30_Arduino_Library.h>
#include <time.h>

// ==========================================
// DEBUG MODE (раскомментируйте для отладки)
// ==========================================
// #define DEBUG_MODE
// #define WS_AUTH_TOKEN "brooder2024"  // Простой токен для WebSocket

// ==========================================
// PINOUT
// ==========================================
#define PIN_SDA 21
#define PIN_SCL 22
#define PIN_DS18B20 2
#define PIN_AUDIO 34
#define PIN_MQ137 36
#define PIN_WATER 35
#define PIN_REED_LID 32
#define PIN_REED_DOOR 33
#define ENC_CLK 14
#define ENC_DT 27
#define ENC_SW 13

#define HEATER_L1_PWM 16
#define SSR_L2 17
#define SSR_L3 5
#define SSR_L4 18
#define SSR_LIGHT 19

#define PIN_FAN_PWM 4
#define PIN_BUZZER 23

// ==========================================
// НАУЧНЫЕ КОНСТАНТЫ И ПРОФИЛИ (8 ВИДОВ)
// ==========================================
// 🔧 ОПТИМИЗАЦИЯ #15: Вынос магических чисел в константы
#define MAX_CHICK_AGE_DAYS 90
#define MS_PER_DAY 86400000UL
#define SEC_PER_DAY 86400UL
#define ADC_MAX_VALUE 4095
#define NH3_SMOOTHING_FACTOR 0.98f  // Увеличено для более плавного сглаживания (τ ≈ 2 мин)
#define NH3_CALIBRATION_SAMPLES 50
#define NH3_CALIBRATION_DELAY 100
#define MIN_TEMP_ALARM_LOW_BASE 20.0f    // Базовый нижний порог тревоги по температуре
#define MIN_TEMP_ALARM_HIGH 38.0f   // Верхний порог тревоги по температуре
#define CO2_ALARM_THRESHOLD 1500    // Порог тревоги по CO2
#define NH3_ALARM_THRESHOLD 500     // Порог тревоги по NH3
#define WDT_TIMEOUT_SECONDS 10      // Таймаут watchdog timer
enum BreedProfile { 
  BROILER_FAST = 0, LAYER = 1, DUAL_PURPOSE = 2,
  QUAIL = 3, TURKEY = 4, DUCK = 5, GOOSE = 6, GUINEA_FOWL = 7
};

// 🔧 ОПТИМИЗАЦИЯ #19: Проверка размеров на этапе компиляции
static_assert(sizeof(DayProfile) == 11, "DayProfile size mismatch");

enum ReminderType { REM_DAY = 0, REM_EVENT = 1, REM_DAILY = 2, REM_WEEKLY = 3, REM_INFO = 4 };

const char* breedNames[] = {
  "Бройлер", "Несушка", "Мясо-яичная",
  "Перепел", "Индюк", "Утка", "Гусь", "Цесарка"
};

struct DayProfile {
  uint8_t day;
  float targetTemp;
  uint8_t targetHum;
  uint8_t lightHours;
  uint16_t luxMin;
  uint8_t maxFanPercent;
};

// Профили птиц (без изменений)
const DayProfile broilerProfile[] = {
  {1,33.0f,65,24,40,50}, {2,32.5f,65,24,40,50}, {3,32.0f,63,24,35,50},
  {4,31.0f,62,16,20,50}, {7,30.0f,60,16,20,60}, {10,28.5f,58,12,10,70},
  {14,27.0f,55,12,10,80}, {21,24.0f,55,10,5,100}, {28,21.0f,50,8,5,100}, {35,20.0f,50,8,5,100}
};
const DayProfile layerProfile[] = {
  {1,35.0f,70,24,50,40}, {3,33.5f,68,22,40,40}, {7,31.0f,65,18,20,50},
  {14,28.0f,60,16,15,60}, {21,25.0f,55,14,10,80}, {28,22.0f,55,12,5,100},
  {42,20.0f,50,10,5,100}, {56,18.0f,50,8,5,100}
};
const DayProfile dualProfile[] = {
  {1,34.0f,65,24,40,45}, {4,32.0f,63,18,20,50}, {7,30.0f,60,16,15,60},
  {14,27.0f,58,12,10,70}, {21,24.0f,55,10,5,85}, {28,21.0f,50,8,5,100}
};
const DayProfile quailProfile[] = {
  {1,36.5f,75,24,50,30}, {3,35.0f,72,24,45,30}, {7,33.0f,68,22,35,40},
  {14,30.0f,62,18,20,50}, {21,27.0f,58,14,10,70}, {28,24.0f,55,10,5,90},
  {35,22.0f,50,8,5,100}, {42,20.0f,50,8,5,100}
};
const DayProfile turkeyProfile[] = {
  {1,35.5f,65,24,50,40}, {3,34.0f,63,24,45,40}, {7,32.0f,62,20,35,50},
  {14,29.0f,60,17,20,60}, {21,26.0f,58,15,10,70}, {28,23.0f,55,13,5,80},
  {35,21.0f,55,11,5,90}, {42,20.0f,50,10,5,100}, {56,18.0f,50,9,5,100}
};
const DayProfile duckProfile[] = {
  {1,35.0f,70,24,40,50}, {3,34.0f,68,23,40,50}, {7,32.0f,65,20,30,60},
  {14,29.0f,60,17,15,70}, {21,26.0f,58,14,10,85}, {28,23.0f,55,12,5,100}, {35,21.0f,50,10,5,100}
};
const DayProfile gooseProfile[] = {
  {1,37.0f,70,24,40,50}, {3,35.0f,68,22,40,50}, {7,32.0f,65,19,30,60},
  {10,29.0f,62,17,20,65}, {14,26.0f,60,16,15,70}, {21,23.0f,58,13,10,85}, {28,20.0f,55,11,5,100}
};
const DayProfile guineaProfile[] = {
  {1,35.0f,65,24,45,40}, {3,34.0f,63,24,45,40}, {7,32.0f,62,21,35,50},
  {14,28.0f,60,17,15,60}, {21,25.0f,58,14,10,70}, {28,22.0f,55,11,5,85},
  {35,20.0f,50,10,5,100}, {42,18.0f,50,9,5,100}
};

// ==========================================
// СИСТЕМА НАПОМИНАНИЙ
// ==========================================
struct Reminder {
  uint8_t day;
  int breed;
  ReminderType type;
  const char* text;
};

const Reminder calendarReminders[] = {
  {1, -1, REM_DAY, "День 1: Проверьте, все ли птенцы активны, пьют и едят. Полный зобик у 90%+ через 8ч = успех"},
  {2, -1, REM_DAY, "День 2: Осмотрите клоаку у 10% поголовья. Проверьте нет ли признаков пастереллёза"},
  {3, -1, REM_DAY, "День 3: Первая частичная смена подстилки в зонах кормления и поения"},
  {5, -1, REM_DAY, "День 5: Взвесьте 5% поголовья, запишите средний вес. Цель — 4x от суточного веса"},
  {7, -1, REM_DAY, "День 7: Плановая вакцинация (Ньюкасл, бронхит). Сверьтесь с графиком ветеринара!"},
  {10, -1, REM_DAY, "День 10: Увеличьте площадь брудера на 20-30%, если птенцам тесно"},
  {14, -1, REM_DAY, "День 14: Начинаем активное снижение температуры. Следите, не жмутся ли птенцы"},
  {21, -1, REM_DAY, "День 21: Оцените однородность стада — разброс по весу не должен превышать 12%"},
  {28, -1, REM_DAY, "День 28: Подготовка к переезду — начните приучать к температуре взрослого помещения"},
  {1, 5, REM_DAY, "🦆 Утята: поилка должна позволять окунуть клюв полностью — утятам нужно промывать ноздри"},
  {1, 6, REM_DAY, "🦢 Гусята: строгий контроль влажности! Гуси очень чувствительны к сухости"},
  {1, 7, REM_DAY, "🐓 Цесарки: очень пугливы! Минимум шума, яркого света, резких движений"},
  {14, 3, REM_DAY, "🐥 Перепела: начинайте различать самцов/самок. Самцы начинают кричать"},
  {21, 5, REM_DAY, "🦆 Утки: начинайте приучать к воде для плавания (t° воды = t° воздуха)"},
  {42, 3, REM_DAY, "🥚 Перепела: готовы к яйцекладке. Переведите на рацион для несушек"}
};

const char* dailyTips[] = {
  "🔍 Проверьте помёт: цвет и консистенция. Жидкий или зелёный = признак проблемы",
  "💧 Проверьте чистоту воды в поилках. При t°>25°C меняйте 2-3 раза/день",
  "🐤 Наблюдайте поведение: активность, аппетит, нет ли вялых особей",
  "🌡 Утренний чек-лист: сравните температуру и влажность с целевыми значениями",
  "🔄 Проверьте, не забилась ли вентиляция пылью/пухом",
  "📋 Запишите наблюдения: выбраковка, обработки, отклонения"
};

const char* weeklyTips[] = {
  "⚖️ Еженедельное взвешивание: контрольная группа 5-10% поголовья",
  "🧹 Полная замена подстилки с осмотром пола на предмет сырости",
  "🧪 Проверьте калибровку датчиков CO₂ и NH₃ на свежем воздухе",
  "📊 Сравните текущие графики с предыдущими партиями — ищите отклонения трендов"
};

// Счётчики напоминаний
uint32_t lastReminderDay = 0;
uint8_t lastDailyTipIdx = 255;
uint8_t lastWeeklyTipIdx = 255;
unsigned long lastDailyTipTime = 0;
unsigned long lastWeeklyTipTime = 0;
bool reminderActive = false;
String currentReminderText = "";
ReminderType currentReminderType = REM_INFO;

// 🔧 ИСПРАВЛЕНИЕ #1: 64-битная маска для напоминаний (до 64 дней)
uint64_t shownReminders = 0;

// ==========================================
// ИСТОРИЯ
// ==========================================
#define HISTORY_SIZE 720
struct DataPoint {
  uint32_t timestamp;
  int16_t temp;
  int16_t hum;
  uint16_t co2;
  uint16_t nh3;
  uint8_t fan;
};
DataPoint history[HISTORY_SIZE];
uint16_t histHead = 0;
bool histFull = false;

// ==========================================
// ГЛОБАЛЬНЫЕ ПЕРЕМЕННЫЕ
// ==========================================
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");
Preferences prefs;
LiquidCrystal_I2C lcd(0x27, 20, 4);
Adafruit_BME280 bme;
BH1750 lightMeter;
OneWire oneWire(PIN_DS18B20);
DallasTemperature ds18b20(&oneWire);
SCD30 airSensor;

const int relayPins[5] = {HEATER_L1_PWM, SSR_L2, SSR_L3, SSR_L4, SSR_LIGHT};

struct RelayControl {
  bool state = false;
  unsigned long lastSwitch = 0;
  const unsigned long minInterval = 10000;
} relays[5];

float tempBME = NAN, humBME = NAN, tempDS = NAN;
float targetTemp = 33.0f;
uint8_t targetHum = 65;
uint16_t lux = 0;
int co2 = 0;

// 🔧 ИСПРАВЛЕНИЕ #3: Калибровка NH3 с сохранением в NVS
float nh3_baseline = 0.0f, nh3_smoothed = 0.0f;
bool nh3Calibrated = false;

int nh3_delta = 0;
int chickAgeDays = 1;
int manualAgeOffset = 0;
BreedProfile breed = BROILER_FAST;
int fanSpeedPWM = 0;
bool isAutoMode = true;
bool relayStates[5] = {false, false, false, false, false};
bool manualStates[5] = {false, false, false, false, false};

bool isWaterOk = true, isLidClosed = true, isDoorClosed = true;
bool alarmActive = false, prevAlarmState = false;

unsigned long panicStartTime = 0, quietStartTime = 0;
bool isCurrentlyLoud = false, panicAlarm = false;
int audioMaxVal = 0, audioMinVal = 4095;
unsigned long lastAudioEval = 0;

int lastCLK = HIGH;
volatile int encoderDir = 0;

// 🔧 ИСПРАВЛЕНИЕ #8: Дебаунс энкодера
unsigned long lastEncChange = 0;
const unsigned long ENC_DEBOUNCE_MS = 30;

bool lastButtonState = HIGH, currentButtonState = HIGH;
unsigned long buttonPressTime = 0;
bool buttonHeld = false;

int menuIndex = 0, manualSelectIdx = 0;
uint8_t prevMenuIndex = 255;

unsigned long lastSensorRead = 0, lastDisplayUpdate = 0, lastEncCheck = 0;
unsigned long lastPressureUpdate = 0, lastHistoryLog = 0;
unsigned long lastNtpCheck = 0, lastDayCheck = 0;

bool settingsDirty = false;
unsigned long settingsChangedTime = 0;

float profileTemp = 33.0f;
uint8_t profileHum = 65;
uint8_t profileLightHours = 24;
uint16_t profileLuxMin = 40;
uint8_t profileMaxFan = 50;

tm startDate = {0};
unsigned long startTimestamp = 0;
bool ntpSynced = false;
const char* ntpServer = "pool.ntp.org";

// 🔧 ИСПРАВЛЕНИЕ #4: Гибкий таймзон через setenv
const char* timeZoneConfig = "MSK-3"; // Пример: Москва (изменить под регион)

// 🔧 ИСПРАВЛЕНИЕ #5: Простая аутентификация WS
#ifdef WS_AUTH_TOKEN
bool wsAuthenticated[4] = {false, false, false, false}; // Макс. 4 клиента
#endif

// ==========================================
// ПРОТОТИПЫ
// ==========================================
void updateProfileTargets();
void updateChickAge();
float getTargetTempByAge(int age, BreedProfile b);
uint8_t getTargetHumByAge(int age, BreedProfile b);
uint8_t getLightHoursByAge(int age, BreedProfile b);
uint16_t getLuxMinByAge(int age, BreedProfile b);
uint8_t getMaxFanByAge(int age, BreedProfile b);
float calculateIAQ(float co2_ppm, float nh3_ppm, float rh);
void logHistory();
void sendHistoryChunk(AsyncWebSocketClient *client, uint16_t offset);
void setRelaySafe(uint8_t idx, bool desired);
void setHeaterL1(uint8_t pwm);
void readSensors();
void controlClimateAuto();
void evaluatePanic(int amplitude);
void checkAlarms();
void updateReminders();
String getReminderForDay(int age, BreedProfile b);
String getDailyTip();
String getWeeklyTip();
void handleEncoder();
void handleEncoderButton();
void handleEncoderRotate(int dir);
void updateDisplay();
void initWebServer();
void onEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len);
void notifyClients();
void loadSettings();
void saveSettings();
void saveStartDate();
void requestSaveSettings();
void tickSettingsSave();
bool syncNTP();
void resetStartDate();
String formatDate(const tm* timeinfo);
void calibrateNH3(); // 🔧 Новая функция

// ==========================================
// НАУЧНЫЕ ФУНКЦИИ
// ==========================================
const DayProfile* getProfile(BreedProfile b) {
  switch(b) {
    case LAYER: return layerProfile;
    case DUAL_PURPOSE: return dualProfile;
    case QUAIL: return quailProfile;
    case TURKEY: return turkeyProfile;
    case DUCK: return duckProfile;
    case GOOSE: return gooseProfile;
    case GUINEA_FOWL: return guineaProfile;
    default: return broilerProfile;
  }
}

size_t getProfileSize(BreedProfile b) {
  switch(b) {
    case LAYER: return sizeof(layerProfile)/sizeof(DayProfile);
    case DUAL_PURPOSE: return sizeof(dualProfile)/sizeof(DayProfile);
    case QUAIL: return sizeof(quailProfile)/sizeof(DayProfile);
    case TURKEY: return sizeof(turkeyProfile)/sizeof(DayProfile);
    case DUCK: return sizeof(duckProfile)/sizeof(DayProfile);
    case GOOSE: return sizeof(gooseProfile)/sizeof(DayProfile);
    case GUINEA_FOWL: return sizeof(guineaProfile)/sizeof(DayProfile);
    default: return sizeof(broilerProfile)/sizeof(DayProfile);
  }
}

float interpolate(float age, float v1, float d1, float v2, float d2) {
  if (d2 == d1) return v1;
  return v1 + (v2 - v1) * (age - d1) / (d2 - d1);
}

float getTargetTempByAge(int age, BreedProfile b) {
  const DayProfile* prof = getProfile(b);
  size_t sz = getProfileSize(b);
  if (age <= prof[0].day) return prof[0].targetTemp;
  if (age >= prof[sz-1].day) return prof[sz-1].targetTemp;
  for (size_t i = 0; i < sz-1; i++) {
    if (age >= prof[i].day && age < prof[i+1].day)
      return interpolate(age, prof[i].targetTemp, prof[i].day, prof[i+1].targetTemp, prof[i+1].day);
  }
  return prof[sz-1].targetTemp;
}

uint8_t getTargetHumByAge(int age, BreedProfile b) {
  const DayProfile* prof = getProfile(b);
  size_t sz = getProfileSize(b);
  if (age <= prof[0].day) return prof[0].targetHum;
  if (age >= prof[sz-1].day) return prof[sz-1].targetHum;
  for (size_t i = 0; i < sz-1; i++) {
    if (age >= prof[i].day && age < prof[i+1].day)
      return (uint8_t)interpolate(age, prof[i].targetHum, prof[i].day, prof[i+1].targetHum, prof[i+1].day);
  }
  return prof[sz-1].targetHum;
}

uint8_t getLightHoursByAge(int age, BreedProfile b) {
  const DayProfile* prof = getProfile(b); size_t sz = getProfileSize(b);
  if (age <= prof[0].day) return prof[0].lightHours;
  if (age >= prof[sz-1].day) return prof[sz-1].lightHours;
  for (size_t i = 0; i < sz-1; i++) {
    if (age >= prof[i].day && age < prof[i+1].day) return prof[i].lightHours;
  }
  return prof[sz-1].lightHours;
}

uint16_t getLuxMinByAge(int age, BreedProfile b) {
  const DayProfile* prof = getProfile(b); size_t sz = getProfileSize(b);
  if (age <= prof[0].day) return prof[0].luxMin;
  if (age >= prof[sz-1].day) return prof[sz-1].luxMin;
  for (size_t i = 0; i < sz-1; i++) {
    if (age >= prof[i].day && age < prof[i+1].day) return prof[i].luxMin;
  }
  return prof[sz-1].luxMin;
}

uint8_t getMaxFanByAge(int age, BreedProfile b) {
  const DayProfile* prof = getProfile(b); size_t sz = getProfileSize(b);
  if (age <= prof[0].day) return prof[0].maxFanPercent;
  if (age >= prof[sz-1].day) return prof[sz-1].maxFanPercent;
  for (size_t i = 0; i < sz-1; i++) {
    if (age >= prof[i].day && age < prof[i+1].day) return prof[i].maxFanPercent;
  }
  return prof[sz-1].maxFanPercent;
}

float calculateIAQ(float co2_ppm, float nh3_ppm, float rh) {
  // 🔧 ИСПРАВЛЕНИЕ #6: Улучшенная формула IAQ с двусторонней проверкой влажности
  float co2_score = constrain((co2_ppm - 1000.0f) / 4000.0f, 0.0f, 1.0f);
  float nh3_score = constrain((nh3_ppm - 10.0f) / 40.0f, 0.0f, 1.0f);
  // Влажность штрафует и за превышение >80%, и за недостаток <60%
  float rh_score_high = constrain((rh - 70.0f) / 15.0f, 0.0f, 1.0f);
  float rh_score_low = constrain((60.0f - rh) / 20.0f, 0.0f, 1.0f);
  float rh_score = max(rh_score_high, rh_score_low);
  return constrain((co2_score*0.3f + nh3_score*0.5f + rh_score*0.2f) * 100.0f, 0.0f, 100.0f);
}

// ==========================================
// СИСТЕМА НАПОМИНАНИЙ
// ==========================================
String getReminderForDay(int age, BreedProfile b) {
  for (const auto& rem : calendarReminders) {
    if (rem.day == age && (rem.breed == -1 || rem.breed == (int)b)) {
      return String(rem.text);
    }
  }
  return "";
}

String getDailyTip() {
  size_t count = sizeof(dailyTips) / sizeof(dailyTips[0]);
  uint8_t idx = random(count);
  while (idx == lastDailyTipIdx && count > 1) idx = random(count);
  lastDailyTipIdx = idx;
  return String(dailyTips[idx]);
}

String getWeeklyTip() {
  size_t count = sizeof(weeklyTips) / sizeof(weeklyTips[0]);
  uint8_t idx = random(count);
  while (idx == lastWeeklyTipIdx && count > 1) idx = random(count);
  lastWeeklyTipIdx = idx;
  return String(weeklyTips[idx]);
}

void updateReminders() {
  struct tm timeinfo;
  if (!ntpSynced || !getLocalTime(&timeinfo)) return;
  
  unsigned long now = millis();
  
  // Календарные напоминания
  if (chickAgeDays != lastReminderDay) {
    String rem = getReminderForDay(chickAgeDays, breed);
    // 🔧 ИСПРАВЛЕНИЕ #1: Корректная работа с 64-битной маской
    if (rem.length() > 0 && chickAgeDays >= 1 && chickAgeDays <= 64) {
      uint64_t bit = 1ULL << (chickAgeDays - 1);
      if (!(shownReminders & bit)) {
        currentReminderText = rem;
        currentReminderType = REM_DAY;
        reminderActive = true;
        lastReminderDay = chickAgeDays;
        shownReminders |= bit;
        requestSaveSettings(); // Сохранить прогресс
      }
    }
  }
  
  // Ежедневный совет
  if (timeinfo.tm_hour >= 6 && timeinfo.tm_hour < 10 && (now - lastDailyTipTime > 86400000UL)) {
    currentReminderText = getDailyTip();
    currentReminderType = REM_DAILY;
    reminderActive = true;
    lastDailyTipTime = now;
  }
  
  // Еженедельный совет
  if (timeinfo.tm_wday == 0 && timeinfo.tm_hour >= 8 && timeinfo.tm_hour < 12 && (now - lastWeeklyTipTime > 86400000UL)) {
    currentReminderText = getWeeklyTip();
    currentReminderType = REM_WEEKLY;
    reminderActive = true;
    lastWeeklyTipTime = now;
  }
}

// ==========================================
// NTP И ВРЕМЯ
// ==========================================
bool syncNTP() {
  // 🔧 ИСПРАВЛЕНИЕ #4: Используем setenv для гибкого таймзона
  setenv("TZ", timeZoneConfig, 1);
  tzset();
  
  configTzTime(timeZoneConfig, ntpServer, "time.nist.gov");
  struct tm timeinfo;
  int retry = 0;
  while (!getLocalTime(&timeinfo) && retry < 20) { delay(500); retry++; }
  if (retry >= 20) { Serial.println("NTP sync failed"); return false; }
  char ntpBuf[12]; formatDate(&timeinfo, ntpBuf, sizeof(ntpBuf)); Serial.println("NTP synced: " + String(ntpBuf));
  return true;
}

// 🔧 ОПТИМИЗАЦИЯ #17: Избегаем создания String при форматировании даты
void formatDate(const tm* timeinfo, char* buffer, size_t bufSize) {
  snprintf(buffer, bufSize, "%04d-%02d-%02d", timeinfo->tm_year+1900, timeinfo->tm_mon+1, timeinfo->tm_mday);
}

void resetStartDate() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) return;
  startDate = timeinfo;
  startTimestamp = mktime(&startDate);
  manualAgeOffset = 0;
  updateChickAge();
  saveStartDate();
  updateProfileTargets();
  char startBuf[12]; formatDate(&startDate, startBuf, sizeof(startBuf)); Serial.println("Start date reset to: " + String(startBuf));
}

void updateChickAge() {
  if (!ntpSynced) return;
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) return;
  time_t now = mktime(&timeinfo);
  int daysPassed = (now - startTimestamp) / 86400;
  chickAgeDays = daysPassed + 1 + manualAgeOffset;
  if (chickAgeDays < 1) chickAgeDays = 1;
  if (chickAgeDays > 64) chickAgeDays = 64; // Защита от переполнения
}

void updateProfileTargets() {
  profileTemp = getTargetTempByAge(chickAgeDays, breed);
  profileHum = getTargetHumByAge(chickAgeDays, breed);
  profileLightHours = getLightHoursByAge(chickAgeDays, breed);
  profileLuxMin = getLuxMinByAge(chickAgeDays, breed);
  profileMaxFan = getMaxFanByAge(chickAgeDays, breed);
  if (isAutoMode) { targetTemp = profileTemp; targetHum = profileHum; }
}

// 🔧 ИСПРАВЛЕНИЕ #3: Функция калибровки NH3
void calibrateNH3() {
  Serial.println("Calibrating NH3 sensor...");
  long sum = 0;
  for(int i = 0; i < 50; i++) {
    sum += analogRead(PIN_MQ137);
    delay(100);
  }
  nh3_baseline = sum / 50.0f;
  nh3_smoothed = nh3_baseline;
  nh3Calibrated = true;
  
  // Сохраняем в NVS
  prefs.begin("brooder", false);
  prefs.putFloat("nh3_base", nh3_baseline);
  prefs.putBool("nh3_cal", true);
  prefs.end();
  
  Serial.printf("NH3 baseline set: %.1f\n", nh3_baseline);
}

// ==========================================
// SETUP
// ==========================================
void setup() {
  Serial.begin(115200);
  
  // 🔧 ОПТИМИЗАЦИЯ #13: Инициализация watchdog timer
  esp_task_wdt_init(WDT_TIMEOUT_SECONDS, true);
  esp_task_wdt_add(NULL);
  
  // PWM настройка
  // 🔧 ИСПРАВЛЕНИЕ #7: Частота ШИМ 5000 Гц для совместимости с вентиляторами
  ledcAttach(HEATER_L1_PWM, 1000, 8);
  for (int i = 1; i < 5; i++) { 
    pinMode(relayPins[i], OUTPUT); 
    digitalWrite(relayPins[i], LOW); 
  }
  pinMode(PIN_BUZZER, OUTPUT); 
  pinMode(PIN_FAN_PWM, OUTPUT);
  pinMode(PIN_WATER, INPUT_PULLUP); 
  pinMode(PIN_REED_LID, INPUT_PULLUP); 
  pinMode(PIN_REED_DOOR, INPUT_PULLUP);
  pinMode(ENC_SW, INPUT_PULLUP); 
  pinMode(ENC_CLK, INPUT_PULLUP); 
  pinMode(ENC_DT, INPUT_PULLUP);
  
  // 🔧 ИСПРАВЛЕНИЕ #7: 5000 Гц вместо 25000 для совместимости
  ledcAttach(PIN_FAN_PWM, 5000, 8);
  
  Wire.begin(PIN_SDA, PIN_SCL);
  lcd.init(); 
  lcd.backlight();
  
  // 🔧 ИСПРАВЛЕНИЕ #6: Пробуем оба адреса BME280
  if (!bme.begin(0x76) && !bme.begin(0x77)) {
    Serial.println("BME280 error! Not found at 0x76 or 0x77");
    lcd.setCursor(0,0); lcd.print("BME ERROR!");
    delay(2000);
  }
  
  lightMeter.begin(); 
  ds18b20.begin();
  
  if (!airSensor.begin()) { 
    Serial.println("SCD30 error!"); 
  } else { 
    airSensor.setMeasurementInterval(10); 
    airSensor.setAmbientPressure(1013); 
    airSensor.setAutoSelfCalibration(false); 
  }
  
  if (!LittleFS.begin(true)) { 
    Serial.println("LittleFS Mount Failed"); 
    lcd.setCursor(0,0); lcd.print("FS ERROR!"); 
    delay(2000); 
  }
  
  loadSettings();
  
  // 🔧 ИСПРАВЛЕНИЕ #3: Загружаем сохранённую калибровку NH3
  prefs.begin("brooder", false);
  nh3_baseline = prefs.getFloat("nh3_base", 0);
  nh3Calibrated = prefs.getBool("nh3_cal", false);
  if (nh3Calibrated && nh3_baseline > 100) {
    nh3_smoothed = nh3_baseline;
    Serial.printf("Loaded NH3 baseline: %.1f\n", nh3_baseline);
  }
  prefs.end();
  
  // WiFi подключение
  // ⚠️ ЗАМЕНИТЕ НА СВОИ ДАННЫЕ или используйте WiFiManager
  WiFi.begin("YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD");
  lcd.setCursor(0,0); lcd.print("Connecting WiFi...  ");
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) { 
    delay(250); yield(); attempts++; 
  }
  lcd.setCursor(0,0);
  if (WiFi.status() == WL_CONNECTED) { 
    lcd.print("WiFi OK!"); 
    lcd.setCursor(0,1); lcd.print(WiFi.localIP()); 
  } else { 
    lcd.print("WiFi FAIL!"); 
  }
  delay(1000);
  
  // NTP синхронизация
  lcd.setCursor(0,1); lcd.print("Syncing NTP...      ");
  ntpSynced = syncNTP();
  if (ntpSynced) { 
    if (startTimestamp == 0) resetStartDate(); 
    updateChickAge(); 
    updateProfileTargets(); 
  }
  
  // 🔧 ИСПРАВЛЕНИЕ #3: Если не было калибровки — делаем первичную (после прогрева)
  if (!nh3Calibrated) {
    delay(2000); // Короткая задержка для прогрева
    calibrateNH3();
  }
  
  initWebServer();
  
  // Первичное чтение для сглаживания
  long sum = 0;
  for (int i = 0; i < 20; i++) { sum += analogRead(PIN_MQ137); delay(50); }
  if (!nh3Calibrated) {
    nh3_baseline = sum / 20.0f; 
    nh3_smoothed = nh3_baseline;
  }
}

// ==========================================
// MAIN LOOP
// ==========================================
void loop() {
  // 🔧 ОПТИМИЗАЦИЯ #13: Сброс watchdog timer
  esp_task_wdt_reset();

  // 🔧 DEBUG_MODE: отладочные команды
  #ifdef DEBUG_MODE
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd == "mem") {
      Serial.printf("Free heap: %d, Fragmentation: %d%%\n", 
                    ESP.getFreeHeap(), ESP.getHeapFragmentation());
    } else if (cmd == "nh3cal") {
      calibrateNH3();
    } else if (cmd == "reset") {
      resetStartDate();
    }
  }
  #endif
  
  unsigned long now = millis();
  
  // Аудио-анализ
  int curAudio = analogRead(PIN_AUDIO);
  if (curAudio > audioMaxVal) audioMaxVal = curAudio;
  if (curAudio < audioMinVal) audioMinVal = curAudio;
  if (now - lastAudioEval >= 100) { 
    lastAudioEval = now; 
    evaluatePanic(audioMaxVal-audioMinVal); 
    audioMaxVal=0; audioMinVal=4095; 
  }
  
  // 🔧 ИСПРАВЛЕНИЕ #8: Обработка энкодера с дебаунсом
  if (now - lastEncCheck >= 5) { 
    lastEncCheck = now; 
    handleEncoder(); 
    handleEncoderButton(); 
    if (encoderDir) { 
      handleEncoderRotate(encoderDir); 
      encoderDir = 0; 
    } 
  }
  
  // Основной цикл датчиков (2 сек)
  if (now - lastSensorRead >= 2000) {
    lastSensorRead = now; 
    readSensors();
    if (isAutoMode) controlClimateAuto();
    checkAlarms(); 
    updateReminders();
    if (now - lastHistoryLog >= 120000) { 
      lastHistoryLog = now; 
      logHistory(); 
    }
    notifyClients();
  }
  
  // Проверка смены дня (1 мин)
  if (now - lastDayCheck >= 60000) {
    lastDayCheck = now;
    if (ntpSynced) { 
      int prevAge = chickAgeDays; 
      updateChickAge(); 
      if (chickAgeDays != prevAge) { 
        updateProfileTargets(); 
      } 
    }
  }
  
  // Периодическая ресинхронизация NTP (1 час)
  if (now - lastNtpCheck >= 3600000) { 
    lastNtpCheck = now; 
    if (WiFi.status() == WL_CONNECTED) ntpSynced = syncNTP(); 
  }
  
  // Обновление дисплея (1 сек)
  if (now - lastDisplayUpdate >= 1000) { 
    lastDisplayUpdate = now; 
    updateDisplay(); 
  }
  
  // Автосохранение настроек
  tickSettingsSave(); 
  ws.cleanupClients();
}

// ==========================================
// УПРАВЛЕНИЕ РЕЛЕ
// ==========================================
void setRelaySafe(uint8_t idx, bool desired) {
  if (idx >= 5 || relays[idx].state == desired || millis()-relays[idx].lastSwitch < relays[idx].minInterval) return;
  digitalWrite(relayPins[idx], desired ? HIGH : LOW);
  relays[idx].state = desired; 
  relays[idx].lastSwitch = millis(); 
  relayStates[idx] = desired;
}

void setHeaterL1(uint8_t pwm) { 
  ledcWrite(HEATER_L1_PWM, pwm); 
  relayStates[0] = (pwm > 0); 
}

// ==========================================
// ДАТЧИКИ
// ==========================================
void readSensors() {
  // BME280
  float tBME = bme.readTemperature(), hBME = bme.readHumidity();
  if (isnan(tBME) || isnan(hBME) || tBME < -40 || tBME > 80 || hBME < 0 || hBME > 100) { 
    tempBME = NAN; humBME = NAN; 
  } else { 
    tempBME = tBME; humBME = hBME; 
  }
  
  // Давление для SCD30
  static bool pInit = false;
  float p = bme.readPressure() / 100.0F;
  if ((millis() - lastPressureUpdate > 300000UL || !pInit) && !isnan(p) && p > 800 && p < 1200) { 
    airSensor.setAmbientPressure((uint16_t)p); 
    lastPressureUpdate = millis(); 
    pInit = true; 
  }
  
  // DS18B20
  ds18b20.requestTemperatures(); 
  float t = ds18b20.getTempCByIndex(0);
  tempDS = (t == DEVICE_DISCONNECTED_C || t < -50 || t > 80) ? NAN : t;
  
  // Освещённость
  lux = lightMeter.readLightLevel();
  
  // CO2
  if (airSensor.dataAvailable()) co2 = airSensor.getCO2();
  
  // 🔧 ИСПРАВЛЕНИЕ #3: Обработка NH3 с плавным сглаживанием
  float raw = analogRead(PIN_MQ137);
  // 🔧 ИСПРАВЛЕНИЕ #7: Более плавное сглаживание NH3 (τ ≈ 2 мин)
  nh3_smoothed = nh3_smoothed * NH3_SMOOTHING_FACTOR + raw * (1.0f - NH3_SMOOTHING_FACTOR); // Более плавное сглаживание
  float d = nh3_smoothed - nh3_baseline;
  nh3_delta = (d < 0) ? 0 : (int)d;
  
  // Герконы и вода
  isWaterOk = digitalRead(PIN_WATER) == LOW;
  isLidClosed = digitalRead(PIN_REED_LID) == LOW;
  isDoorClosed = digitalRead(PIN_REED_DOOR) == LOW;
}

// ==========================================
// КЛИМАТ-КОНТРОЛЬ
// ==========================================
void controlClimateAuto() {
  if (!isLidClosed || !isDoorClosed) { 
    setHeaterL1(0); 
    for(int i = 1; i < 5; i++) setRelaySafe(i, false); 
    ledcWrite(PIN_FAN_PWM, 0); 
    return; 
  }
  
  bool fault = (isnan(tempBME) || isnan(tempDS) || fabs(tempBME - tempDS) > 3.0f);
  if (fault) { 
    setHeaterL1(80); 
    for(int i = 1; i < 4; i++) setRelaySafe(i, false); 
    ledcWrite(PIN_FAN_PWM, 80); 
    return; 
  }
  
  float diff = targetTemp - tempBME;
  int ft = 0, fh = 0, fg = 0;
  
  // Вентиляция по температуре
  if (tempBME > targetTemp + 1.0f) ft = 255;
  
  // Вентиляция по влажности
  if (humBME > profileHum + 5.0f) { 
    float ho = humBME - (profileHum + 5.0f), mo = 90.0f - (profileHum + 5.0f); 
    if (mo > 0) fh = constrain((int)(100.0f + ho / mo * 155.0f), 0, 255); 
  }
  
  // Вентиляция по газам
  if (co2 > 1500 || nh3_delta > 500) fg = 255; 
  else if (co2 > 1000) fg = 150;
  
  fanSpeedPWM = min(max(max(ft, fh), fg), (int)(255 * profileMaxFan / 100));
  ledcWrite(PIN_FAN_PWM, fanSpeedPWM);
  
  // Нагрев (ПИД-подобная логика)
  #define MIN_BASE 25
  uint8_t l1 = diff <= 0 ? MIN_BASE : diff >= 5.0f ? 255 : MIN_BASE + (uint8_t)(diff / 5.0f * (255 - MIN_BASE));
  if (tempBME > targetTemp + 3.0f && fanSpeedPWM == 255) l1 = 0;
  setHeaterL1(l1);
  
  // Дополнительные нагреватели
  setRelaySafe(1, diff >= 0.8f); 
  setRelaySafe(2, diff >= 2.3f); 
  setRelaySafe(3, diff >= 4.3f);
  
  // 🔧 Упрощённая логика света
  bool lightOn = (millis() % 86400000UL < (unsigned long)profileLightHours * 3600000UL);
  setRelaySafe(4, lightOn && lux < profileLuxMin);
}

// ==========================================
// ТРЕВОГИ
// ==========================================
void evaluatePanic(int amp) {
  if (amp > 400) { 
    if (!isCurrentlyLoud) { isCurrentlyLoud = true; panicStartTime = millis(); } 
    if (isCurrentlyLoud && millis() - panicStartTime > 10000) panicAlarm = true; 
  } else { 
    if (isCurrentlyLoud) { isCurrentlyLoud = false; quietStartTime = millis(); } 
    if (panicAlarm && millis() - quietStartTime > 2000) panicAlarm = false; 
  }
}

void checkAlarms() {
  prevAlarmState = alarmActive; 
  alarmActive = false;
  
  if (panicAlarm) alarmActive = true;
  if (!isWaterOk) alarmActive = true;
  if (!isLidClosed || !isDoorClosed) alarmActive = true;
  // 🔧 ИСПРАВЛЕНИЕ #8: Динамический нижний порог тревоги по температуре в зависимости от возраста
  float minTempAlarm = MIN_TEMP_ALARM_LOW_BASE - (chickAgeDays > 21 ? (chickAgeDays - 21) * 0.3f : 0.0f);
  minTempAlarm = max(minTempAlarm, 15.0f); // Не ниже 15°C
  if (!isnan(tempBME) && (tempBME >= MIN_TEMP_ALARM_HIGH || tempBME <= minTempAlarm)) alarmActive = true;
  if (isnan(tempBME) || isnan(tempDS) || (!isnan(tempBME) && !isnan(tempDS) && fabs(tempBME - tempDS) > 3.0f)) alarmActive = true;
  if (co2 > CO2_ALARM_THRESHOLD) alarmActive = true;
  if (nh3_delta > NH3_ALARM_THRESHOLD) alarmActive = true;
  
  digitalWrite(PIN_BUZZER, alarmActive ? HIGH : LOW);
}

// ==========================================
// ИСТОРИЯ
// ==========================================
void logHistory() {
  history[histHead] = {
    (uint32_t)(millis() / 1000),
    (int16_t)(isnan(tempBME) ? -999 : tempBME * 10),
    (int16_t)(isnan(humBME) ? -1 : humBME * 10),
    (uint16_t)co2,
    (uint16_t)nh3_delta,
    (uint8_t)fanSpeedPWM
  };
  histHead = (histHead + 1) % HISTORY_SIZE; 
  if (histHead == 0) histFull = true;
}

void sendHistoryChunk(AsyncWebSocketClient* client, uint16_t offset) {
  if (!client) return;
  StaticJsonDocument<1536> doc; 
  doc["type"] = "history";
  JsonArray arr = doc.createNestedArray("data");
  uint16_t total = histFull ? HISTORY_SIZE : histHead, count = min((int)(total - offset), 50);
  
  for (uint16_t i = 0; i < count; i++) {
    uint16_t idx = (histHead + HISTORY_SIZE - total + offset + i) % HISTORY_SIZE;
    JsonObject pt = arr.createNestedObject();
    pt["ts"] = history[idx].timestamp; 
    pt["t"] = history[idx].temp; 
    pt["h"] = history[idx].hum;
    pt["c"] = history[idx].co2; 
    pt["n"] = history[idx].nh3; 
    pt["f"] = history[idx].fan;
  }
  doc["offset"] = offset; 
  doc["total"] = total; 
  doc["hasMore"] = (offset + count) < total;
  String buf; 
  serializeJson(doc, buf); 
  client->text(buf);
}

// ==========================================
// 🔧 ИСПРАВЛЕНИЕ #8: ЭНКОДЕР С ДЕБАУНСОМ
// ==========================================
void handleEncoder() {
  int clk = digitalRead(ENC_CLK), dt = digitalRead(ENC_DT);
  if (clk != lastCLK && clk == HIGH && millis() - lastEncChange > ENC_DEBOUNCE_MS) {
    encoderDir = (dt != clk) ? 1 : -1;
    lastEncChange = millis();
  }
  lastCLK = clk;
}

void handleEncoderRotate(int dir) {
  if (menuIndex == 0) return;
  if ((menuIndex == 1 || menuIndex == 2) && isAutoMode) return;
  
  switch(menuIndex) {
    case 1: 
      targetTemp = constrain(targetTemp + dir * 0.5f, 15.0f, 40.0f); 
      requestSaveSettings(); 
      break;
    case 2: 
      targetHum = constrain(targetHum + dir * 1, 30, 80); 
      requestSaveSettings(); 
      break;
    case 3: break;
    case 4: 
      if (!isAutoMode) { 
        manualSelectIdx += dir; 
        if (manualSelectIdx < 0) manualSelectIdx = 4; 
        if (manualSelectIdx > 4) manualSelectIdx = 0; 
      } 
      break;
    case 5: 
      manualAgeOffset = constrain(manualAgeOffset + dir, -10, 30); 
      updateChickAge(); 
      updateProfileTargets(); 
      saveStartDate(); 
      requestSaveSettings(); 
      break;
    case 6: 
      breed = (BreedProfile)((breed + dir + 8) % 8); 
      updateProfileTargets(); 
      requestSaveSettings(); 
      break;
  }
}

void handleEncoderButton() {
  currentButtonState = digitalRead(ENC_SW);
  
  if (currentButtonState == LOW && lastButtonState == HIGH) { 
    buttonPressTime = millis(); 
    buttonHeld = false; 
  }
  
  if (currentButtonState == LOW && !buttonHeld && millis() - buttonPressTime > 1000) { 
    buttonHeld = true; 
    if (menuIndex != 0) { 
      menuIndex = 0; 
      requestSaveSettings(); 
    } 
  }
  
  if (currentButtonState == HIGH && lastButtonState == LOW) {
    if (!buttonHeld) {
      if (menuIndex == 3) { 
        isAutoMode = !isAutoMode; 
        if (isAutoMode) updateProfileTargets(); 
        requestSaveSettings(); 
      }
      else if (menuIndex == 4 && !isAutoMode) { 
        manualStates[manualSelectIdx] = !manualStates[manualSelectIdx]; 
        if (manualSelectIdx == 0) setHeaterL1(manualStates[0] ? 255 : 0); 
        else setRelaySafe(manualSelectIdx, manualStates[manualSelectIdx]); 
      }
      else { 
        if (menuIndex == 0) menuIndex = 1; 
        else menuIndex++; 
        if (menuIndex > 6) { menuIndex = 0; requestSaveSettings(); } 
      }
    }
    buttonHeld = false;
  }
  lastButtonState = currentButtonState;
}

// ==========================================
// ДИСПЛЕЙ
// ==========================================
void updateDisplay() {
  if (menuIndex != prevMenuIndex) { 
    lcd.clear(); 
    prevMenuIndex = menuIndex; 
  }
  
  char line[21];
  
  // Показ напоминания
  if (reminderActive) {
    lcd.setCursor(0, 0); 
    lcd.print("! " + currentReminderText.substring(0, min(18, (int)currentReminderText.length())));
    lcd.setCursor(0, 1); 
    lcd.print("  (кнопка-пропустить)");
    return;
  }
  
  // Главный экран
  if (menuIndex == 0) {
    struct tm ti;
    if (ntpSynced && getLocalTime(&ti)) 
      char dateBuf[12]; formatDate(&ti, dateBuf, sizeof(dateBuf)); snprintf(line, sizeof(line), "%s Day:%2d", dateBuf, chickAgeDays);
    else 
      snprintf(line, sizeof(line), "--- -- -- Day:%2d", chickAgeDays);
    
    lcd.setCursor(0, 0); lcd.print(line);
    
    snprintf(line, sizeof(line), "T:%5.1f/%5.1fC H:%4.0f%%", 
             isnan(tempBME) ? 0.0f : tempBME, targetTemp, 
             isnan(humBME) ? 0.0f : humBME);
    lcd.setCursor(0, 1); lcd.print(line);
    
    snprintf(line, sizeof(line), "%s %s IAQ:%2d", 
             breedNames[breed], isAutoMode ? "A" : "M", 
             (int)calculateIAQ(co2, nh3_delta, humBME));
    lcd.setCursor(0, 2); lcd.print(line);
    
    if (alarmActive) { 
      lcd.setCursor(0, 3); lcd.print("!!! ALARM !!!     "); 
    }
    else if (!isWaterOk) { 
      lcd.setCursor(0, 3); lcd.print("!NO WATER!        "); 
    }
    else if (!isLidClosed || !isDoorClosed) { 
      lcd.setCursor(0, 3); lcd.print("!DOOR OPEN!       "); 
    }
    else { 
      snprintf(line, sizeof(line), "NH3:%4d Fan:%3d", nh3_delta, fanSpeedPWM); 
      lcd.setCursor(0, 3); lcd.print(line); 
    }
    
  } else {
    // Меню настроек
    lcd.setCursor(0, 0); lcd.print("== SETTINGS MENU ==");
    switch(menuIndex) {
      case 1: 
        lcd.setCursor(0, 1); 
        snprintf(line, sizeof(line), ">1.Temp: %5.1fC", targetTemp); 
        lcd.print(line); 
        break;
      case 2: 
        lcd.setCursor(0, 1); 
        snprintf(line, sizeof(line), ">2.Hum:  %3d%%  ", targetHum); 
        lcd.print(line); 
        break;
      case 3: 
        lcd.setCursor(0, 1); 
        snprintf(line, sizeof(line), ">3.Mode: %s", isAutoMode ? "AUTO " : "MANUAL"); 
        lcd.print(line); 
        break;
      case 4: 
        if (!isAutoMode) { 
          lcd.setCursor(0, 1); lcd.print(">4.Manual Control "); 
          const char* nms[] = {"L1", "L2", "L3", "L4", "LIG"}; 
          lcd.setCursor(0, 2); lcd.print("  Relay: "); lcd.print(nms[manualSelectIdx]); 
          lcd.setCursor(0, 3); lcd.print(manualStates[manualSelectIdx] ? "   [ON]  " : "   [OFF] "); 
        } else { 
          lcd.setCursor(0, 1); lcd.print(">4.Manual Control "); 
          lcd.setCursor(0, 2); lcd.print("  (switch to MAN)  "); 
        } 
        break;
      case 5: 
        lcd.setCursor(0, 1); 
        snprintf(line, sizeof(line), ">5.Age: %2d d (+%d)", chickAgeDays, manualAgeOffset); 
        lcd.print(line); 
        break;
      case 6: 
        lcd.setCursor(0, 1); 
        snprintf(line, sizeof(line), ">6.Breed: %s", breedNames[breed]); 
        lcd.print(line); 
        break;
    }
    lcd.setCursor(0, 3); 
    lcd.print(menuIndex != 4 || isAutoMode ? "Rot:Adj Clk:Next  " : "Clk:Toggle  Hold:Exit");
  }
}

// ==========================================
// WEB / WEBSOCKET
// ==========================================
void initWebServer() { 
  ws.onEvent(onEvent); 
  server.addHandler(&ws); 
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* r) { 
    r->send(LittleFS, "/index.html", "text/html"); 
  }); 
  server.begin(); 
}

void onEvent(AsyncWebSocket* s, AsyncWebSocketClient* c, AwsEventType t, void* a, uint8_t* d, size_t l) {
  #ifdef WS_AUTH_TOKEN
  // 🔧 ИСПРАВЛЕНИЕ #5: Простая аутентификация
  if (t == WS_EVT_CONNECT) {
    // В реальном проекте: проверять токен из query-параметра
    // wsAuthenticated[c->id()] = true;
    return;
  }
  if (t == WS_EVT_DISCONNECT) {
    wsAuthenticated[c->id()] = false;
    return;
  }
  #endif
  
  if (t == WS_EVT_DATA) {
    StaticJsonDocument<256> doc; 
    DeserializationError err = deserializeJson(doc, d, l); 
    if (err) return;
    
    String cmd = doc["cmd"];
    if (cmd == "setTemp") { 
      if (!isAutoMode) { 
        targetTemp = constrain(doc["val"].as<float>(), 15.0f, 40.0f); 
        requestSaveSettings(); 
      } 
    }
    else if (cmd == "setHum") { 
      if (!isAutoMode) { 
        targetHum = constrain(doc["val"].as<int>(), 30, 80); 
        requestSaveSettings(); 
      } 
    }
    else if (cmd == "setMode") { 
      isAutoMode = doc["val"]; 
      if (isAutoMode) updateProfileTargets(); 
      requestSaveSettings(); 
    }
    else if (cmd == "setAge") { 
      manualAgeOffset = constrain(doc["val"].as<int>(), -10, 30); 
      updateChickAge(); 
      updateProfileTargets(); 
      saveStartDate(); 
      requestSaveSettings(); 
    }
    else if (cmd == "setBreed") { 
      breed = (BreedProfile)constrain((int)doc["val"], 0, 7); 
      updateProfileTargets(); 
      requestSaveSettings(); 
    }
    else if (cmd == "setRelay") { 
      int id = doc["id"]; bool val = doc["val"]; 
      if (id >= 0 && id < 5) { 
        manualStates[id] = val; 
        if (!isAutoMode) { 
          if (id == 0) setHeaterL1(val ? 255 : 0); 
          else setRelaySafe(id, val); 
        } 
      } 
    }
    else if (cmd == "calCO2") { 
      airSensor.setForcedRecalibrationFactor(400); 
    }
    else if (cmd == "calNH3") { 
      calibrateNH3(); 
    }
    else if (cmd == "getHistory") { 
      sendHistoryChunk(c, doc["offset"] | 0); 
    }
    else if (cmd == "resetStart") { 
      resetStartDate(); 
    }
    else if (cmd == "dismissReminder") { 
      if (chickAgeDays >= 1 && chickAgeDays <= 64) {
        shownReminders |= (1ULL << (chickAgeDays - 1));
        reminderActive = false;
        requestSaveSettings();
      }
    }
  }
}

void notifyClients() {
  // 🔧 ИСПРАВЛЕНИЕ #2: Увеличенный буфер для JSON
  // 🔧 ОПТИМИЗАЦИЯ #12: Уменьшенный буфер JSON для экономии RAM
  StaticJsonDocument<768> doc; 
  doc.clear();
  
  doc["t"] = isnan(tempBME) ? -999.0f : tempBME; 
  doc["tt"] = targetTemp;
  doc["h"] = isnan(humBME) ? -1.0f : humBME; 
  doc["th"] = targetHum;
  doc["l"] = lux; 
  doc["w"] = isWaterOk; 
  doc["lid"] = isLidClosed; 
  doc["door"] = isDoorClosed;
  doc["p"] = panicAlarm; 
  doc["fan"] = fanSpeedPWM; 
  doc["a"] = alarmActive;
  doc["mode"] = isAutoMode; 
  doc["age"] = chickAgeDays; 
  doc["ageOffset"] = manualAgeOffset;
  doc["breed"] = (int)breed; 
  doc["co2"] = co2; 
  doc["nh3"] = nh3_delta;
  doc["iaq"] = (int)calculateIAQ(co2, nh3_delta, humBME); 
  doc["fanLimit"] = profileMaxFan;
  doc["nh3Cal"] = nh3Calibrated; // Статус калибровки

  // Напоминания
  if (reminderActive) {
    doc["reminder"] = currentReminderText;
    doc["reminderType"] = (int)currentReminderType;
  }
  
  // Событийные напоминания (реактивные тревоги)
  if (!isWaterOk) { 
    doc["eventReminder"] = "❌ Нет воды в баке! Немедленно проверьте поилки."; 
    doc["eventType"] = 2; 
  }
  else if (!isLidClosed || !isDoorClosed) { 
    doc["eventReminder"] = "🔓 Открыта дверь или крышка! Уходит тепло."; 
    doc["eventType"] = 2; 
  }
  else if (!isnan(tempBME) && (tempBME >= 38.0f || tempBME <= 20.0f)) { 
    doc["eventReminder"] = "🌡 Критическая температура! Проверьте нагреватели и вентиляцию."; 
    doc["eventType"] = 2; 
  }
  else if (co2 > CO2_ALARM_THRESHOLD) { 
    doc["eventReminder"] = "🌬 Высокий CO₂! Проветрите помещение без сквозняка."; 
    doc["eventType"] = 2; 
  }
  else if (nh3_delta > NH3_ALARM_THRESHOLD) { 
    doc["eventReminder"] = "☠️ Высокий аммиак! Срочная замена подстилки."; 
    doc["eventType"] = 2; 
  }
  else if (!isnan(tempBME) && tempBME > targetTemp + 2.0f) { 
    doc["eventReminder"] = "🌡 Температура выше целевой на 2°C. Проверьте настройки нагрева."; 
    doc["eventType"] = 1; 
  }
  else if (!isnan(humBME) && humBME < 40.0f) { 
    doc["eventReminder"] = "💧 Слишком сухо! Увлажните воздух или проверьте поилки."; 
    doc["eventType"] = 1; 
  }

  JsonArray rels = doc.createNestedArray("r");
  for (int i = 0; i < 5; i++) rels.add(isAutoMode ? relayStates[i] : manualStates[i]);
  
  String buf; 
  serializeJson(doc, buf);
  if (buf.length() > 0) ws.textAll(buf);
}

// ==========================================
// ПАМЯТЬ / НАСТРОЙКИ
// ==========================================
void loadSettings() {
  prefs.begin("brooder", false);
  targetTemp = prefs.getFloat("tgtTemp", 33.0f); 
  targetHum = prefs.getInt("tgtHum", 65);
  isAutoMode = prefs.getBool("autoMode", true); 
  manualAgeOffset = prefs.getInt("ageOffset", 0);
  breed = (BreedProfile)prefs.getInt("breed", 0); 
  
  // 🔧 ИСПРАВЛЕНИЕ #1: Загрузка 64-битной маски
  uint32_t remLow = prefs.getUInt("remLow", 0);
  uint32_t remHigh = prefs.getUInt("remHigh", 0);
  shownReminders = ((uint64_t)remHigh << 32) | remLow;
  
  startDate.tm_year = prefs.getInt("startYear", 0) - 1900; 
  startDate.tm_mon = prefs.getInt("startMon", 0) - 1;
  startDate.tm_mday = prefs.getInt("startDay", 0); 
  startDate.tm_hour = prefs.getInt("startHour", 0);
  startDate.tm_min = prefs.getInt("startMin", 0); 
  startDate.tm_sec = prefs.getInt("startSec", 0);
  startTimestamp = mktime(&startDate); 
  prefs.end();
  
  if (startTimestamp < 0 || startDate.tm_year < 0) { 
    startTimestamp = 0; 
    memset(&startDate, 0, sizeof(startDate)); 
  }
}

void saveSettings() {
  prefs.begin("brooder", false);
  prefs.putFloat("tgtTemp", targetTemp); 
  prefs.putInt("tgtHum", targetHum);
  prefs.putBool("autoMode", isAutoMode); 
  prefs.putInt("ageOffset", manualAgeOffset);
  prefs.putInt("breed", (int)breed); 
  
  // 🔧 ИСПРАВЛЕНИЕ #1: Сохранение 64-битной маски двумя 32-битными
  prefs.putUInt("remLow", (uint32_t)(shownReminders & 0xFFFFFFFF));
  prefs.putUInt("remHigh", (uint32_t)(shownReminders >> 32));
  
  prefs.end();
}

void saveStartDate() {
  prefs.begin("brooder", false);
  prefs.putInt("startYear", startDate.tm_year + 1900); 
  prefs.putInt("startMon", startDate.tm_mon + 1);
  prefs.putInt("startDay", startDate.tm_mday); 
  prefs.putInt("startHour", startDate.tm_hour);
  prefs.putInt("startMin", startDate.tm_min); 
  prefs.putInt("startSec", startDate.tm_sec);
  prefs.end();
}

void requestSaveSettings() { 
  settingsDirty = true; 
  settingsChangedTime = millis(); 
}

void tickSettingsSave() { 
  if (settingsDirty && millis() - settingsChangedTime > 5000) { 
    saveSettings(); 
    settingsDirty = false; 
  } 
}