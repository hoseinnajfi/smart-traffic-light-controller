#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <TM1637Display.h>

// 4 x 74HC595 (the 4th one drives the pedestrian crossings)
#define PIN_DATA  23
#define PIN_CLOCK 18
#define PIN_LATCH 5

#define BTN_PED   4
#define SW_NIGHT  19

// order everywhere: north, east, south, west
const int CAR_PIN[4] = { 34, 35, 32, 33 };

// countdown displays (Iranian style), shared CLK.
// north and south always move together, so they share one DIO line (same for east and west)
#define CD_CLK 13
TM1637Display cdRed[2]   = { TM1637Display(CD_CLK, 16), TM1637Display(CD_CLK, 2) };   // N-S, E-W
TM1637Display cdGreen[2] = { TM1637Display(CD_CLK, 17), TM1637Display(CD_CLK, 15) };  // N-S, E-W
const uint16_t STRAIGHT[2] = { 0x05, 0x0A };

#define MAX_CARS   20
#define T_LEFT     5000
#define T_YELLOW   3000
#define T_ALLRED   1500
#define T_WALK     7000
#define T_WALK_END 4000

// green mask: bit 0-3 straight, bit 4-7 left turn, bit 8 pedestrians
#define WALK 0x100
const uint16_t PHASE[4] = { 0x05, 0x50, 0x0A, 0xA0 };
const char *PHASE_NAME[4] = { "N-S STRAIGHT", "N-S LEFT", "E-W STRAIGHT", "E-W LEFT" };

enum State { GREEN, YELLOW, ALLRED, NIGHT };

struct Plan {
  uint16_t mask;
  int phase;      // -1 if it is not a normal phase
  bool night;
};

struct Status {
  char title[21];
  int left;
  int cars[4];
  bool ped;
};

LiquidCrystal_I2C lcd(0x27, 20, 4);
SemaphoreHandle_t lock;
QueueHandle_t btnQueue;
Status shared;

// used only by controlTask
State state = ALLRED;
Plan cur = { 0, -1, false };
Plan nxt = { 0, -1, false };
int lastPhase = 3;
uint32_t since = 0, duration = T_ALLRED;
bool pedPending = false;

void IRAM_ATTR onButton() {       // pedestrian button
  int id = 0;
  BaseType_t woken = pdFALSE;
  xQueueSendFromISR(btnQueue, &id, &woken);
  if (woken) portYIELD_FROM_ISR();
}

uint32_t greenTime(int phase) {
  if (phase == 1 || phase == 3) return T_LEFT;
  int a = phase == 0 ? 0 : 1;
  xSemaphoreTake(lock, portMAX_DELAY);
  int cars = max(shared.cars[a], shared.cars[a + 2]);
  xSemaphoreGive(lock);
  return 5000 + cars * 500;       // 5 to 15 s
}

Plan choose() {
  if (pedPending && cur.mask != WALK) return { WALK, -1, false };
  if (digitalRead(SW_NIGHT) == LOW) return { 0, -1, true };
  int p = (lastPhase + 1) % 4;
  return { PHASE[p], p, false };
}

void enter(State s, uint32_t ms) {
  state = s;
  since = millis();
  duration = ms;
}

void startNext() {
  cur = nxt;
  if (cur.night) {
    enter(NIGHT, 0);
    Serial.println("NIGHT");
  } else if (cur.mask == WALK) {
    pedPending = false;
    enter(GREEN, T_WALK);
    Serial.println("WALK");
  } else {
    lastPhase = cur.phase;
    enter(GREEN, greenTime(cur.phase));
    Serial.printf("%s %lu s\n", PHASE_NAME[cur.phase], (unsigned long)duration / 1000);
  }
}

void leave() {
  nxt = choose();
  enter(YELLOW, cur.mask == WALK ? T_WALK_END : T_YELLOW);
}

void updateState() {
  bool timeUp = millis() - since >= duration;
  switch (state) {
    case GREEN:
      if (timeUp) leave();
      break;
    case YELLOW:
      if (timeUp) enter(ALLRED, T_ALLRED);
      break;
    case ALLRED:
      if (!timeUp) break;
      startNext();
      break;
    case NIGHT:
      if (pedPending || digitalRead(SW_NIGHT) == HIGH) leave();
      break;
  }
}

void showLights() {
  bool blink = (millis() / 400) % 2;
  uint16_t keep = cur.mask & nxt.mask;    // stays green between two plans
  uint16_t green = state == GREEN ? cur.mask : state == NIGHT ? 0 : keep;
  uint16_t ending = state == YELLOW ? cur.mask & ~keep : 0;
  uint32_t out = 0;

  for (int d = 0; d < 4; d++) {
    bool main = d % 2 == 0;               // north-south is the main road
    bool g = green & (1 << d);
    bool y = ending & (1 << d);
    bool r = !g && !y;
    bool l = (green & (0x10 << d)) || ((ending & (0x10 << d)) && blink);
    if (cur.night && state == NIGHT) {     // main: blinking yellow, minor: blinking red
      y = main && blink;
      r = !main && blink;
    } else if (cur.night && state == YELLOW && main) {
      y = true;
      r = false;
    }
    out |= (uint32_t)(r | y << 1 | g << 2 | l << 3) << (d * 4);
  }

  // pedestrian crossings, one on each side (Iranian style): people cross a road
  // while its cars are stopped, i.e. north/south crossings walk during E-W straight
  // and east/west crossings during N-S straight. Green blinks for the last 3 s.
  // The pedestrian button still gives every crossing a walk at once.
  bool walkEnd = ending & WALK;
  int32_t left = (int32_t)duration - (int32_t)(millis() - since);
  for (int d = 0; d < 4; d++) {
    uint16_t freeMask = PHASE[d % 2 == 0 ? 2 : 0];
    bool mine = state == GREEN && cur.mask == freeMask;
    bool allowed = (green & WALK) || walkEnd || mine;     // red stays off while green blinks
    bool ending3 = walkEnd || (mine && left <= 3000);
    bool walk = allowed && (!ending3 || blink);
    bool off = cur.night && state == NIGHT;
    bool stop = !allowed && !off;
    out |= (uint32_t)(stop | walk << 1) << (24 + d * 2);
  }

  digitalWrite(PIN_LATCH, LOW);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out >> 24);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out >> 16);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out >> 8);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out);
  digitalWrite(PIN_LATCH, HIGH);
}

// simulated choose(): what comes after `c` if nothing new is pressed
bool predictNext(const Plan &c, int lp, bool &ped, Plan &n) {
  if (ped && c.mask != WALK) { n = { WALK, -1, false }; return true; }
  if (digitalRead(SW_NIGHT) == LOW) return false;
  int p = (lp + 1) % 4;
  n = { PHASE[p], p, false };
  return true;
}

// ms until the straight lights in `bits` turn green (-1 = unknown)
int32_t untilGreen(uint16_t bits) {
  int32_t acc = (int32_t)duration - (int32_t)(millis() - since);
  if (acc < 0) acc = 0;
  State s = state;
  Plan c = cur, n = nxt;
  int lp = lastPhase;
  bool ped = pedPending;
  for (int i = 0; i < 12; i++) {
    switch (s) {
      case GREEN:
        if (!predictNext(c, lp, ped, n)) return -1;
        s = YELLOW;
        acc += c.mask == WALK ? T_WALK_END : T_YELLOW;
        break;
      case YELLOW:
        s = ALLRED;
        acc += T_ALLRED;
        break;
      case ALLRED:
        if (n.night) return -1;
        c = n;
        if (c.mask & bits) return acc;
        if (c.mask == WALK) { ped = false; acc += T_WALK; }
        else { lp = c.phase; acc += greenTime(lp); }
        s = GREEN;
        break;
      default:
        return -1;
    }
  }
  return -1;
}

void showNum(TM1637Display &d, int &last, int v) {
  if (v == last) return;          // only write when the number changes
  last = v;
  if (v < 0) d.clear();
  else d.showNumberDec(min(v, 99), false, 2, 2);
}

void showCountdown() {
  static int lastR[2] = { -2, -2 }, lastG[2] = { -2, -2 };
  // no countdown in night mode
  bool off = state == NIGHT || cur.night;
  for (int a = 0; a < 2; a++) {
    int red = -1, green = -1;
    bool mine = cur.mask & STRAIGHT[a];
    if (!off) {
      if (state == GREEN && mine) {
        green = ((int32_t)duration - (int32_t)(millis() - since) + 999) / 1000;
        if (green < 0) green = 0;
      } else if (!(state == YELLOW && mine)) {
        int32_t u = untilGreen(STRAIGHT[a]);
        if (u >= 0) red = (u + 999) / 1000;
      }
    }
    showNum(cdRed[a], lastR[a], red);
    showNum(cdGreen[a], lastG[a], green);
  }
}

void updateStatus() {
  int left = state == NIGHT ? 0 : (int)(duration - (millis() - since) + 999) / 1000;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (state == YELLOW) strcpy(shared.title, "CHANGING");
  else if (state == ALLRED) strcpy(shared.title, "ALL RED");
  else if (state == NIGHT) strcpy(shared.title, "NIGHT MODE");
  else if (cur.mask == WALK) strcpy(shared.title, "PEDESTRIANS");
  else strcpy(shared.title, PHASE_NAME[cur.phase]);
  shared.left = max(left, 0);
  shared.ped = pedPending;
  xSemaphoreGive(lock);
}

void controlTask(void *) {
  TickType_t t = xTaskGetTickCount();
  for (;;) {
    int id;
    while (xQueueReceive(btnQueue, &id, 0)) {
      if (cur.mask != WALK || state == ALLRED) pedPending = true;
    }
    updateState();
    showLights();
    showCountdown();
    updateStatus();
    vTaskDelayUntil(&t, pdMS_TO_TICKS(50));
  }
}

void sensorTask(void *) {
  TickType_t t = xTaskGetTickCount();
  for (;;) {
    int c[4];
    for (int i = 0; i < 4; i++) c[i] = map(analogRead(CAR_PIN[i]), 0, 4095, 0, MAX_CARS);
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(shared.cars, c, sizeof(c));
    xSemaphoreGive(lock);
    vTaskDelayUntil(&t, pdMS_TO_TICKS(200));
  }
}

void displayTask(void *) {
  char line[32];
  for (;;) {
    xSemaphoreTake(lock, portMAX_DELAY);
    Status s = shared;
    xSemaphoreGive(lock);
    lcd.setCursor(0, 0);
    snprintf(line, 21, "%-20s", s.title);
    lcd.print(line);
    lcd.setCursor(0, 1);
    snprintf(line, 21, "Time left: %2ds      ", s.left);
    lcd.print(line);
    lcd.setCursor(0, 2);
    snprintf(line, 21, "N:%-2d E:%-2d S:%-2d W:%-2d ", s.cars[0], s.cars[1], s.cars[2], s.cars[3]);
    lcd.print(line);
    lcd.setCursor(0, 3);
    lcd.print(s.ped ? "Pedestrian waiting  " : "                    ");
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_DATA, OUTPUT);
  pinMode(PIN_CLOCK, OUTPUT);
  pinMode(PIN_LATCH, OUTPUT);
  pinMode(SW_NIGHT, INPUT_PULLUP);
  pinMode(BTN_PED, INPUT_PULLUP);

  lcd.init();
  lcd.backlight();
  for (int a = 0; a < 2; a++) {
    cdRed[a].setBrightness(7);
    cdGreen[a].setBrightness(7);
    cdRed[a].clear();
    cdGreen[a].clear();
  }

  lock = xSemaphoreCreateMutex();
  btnQueue = xQueueCreate(16, sizeof(int));
  nxt = choose();
  since = millis();

  attachInterrupt(digitalPinToInterrupt(BTN_PED), onButton, FALLING);

  xTaskCreate(controlTask, "control", 4096, NULL, 3, NULL);
  xTaskCreate(sensorTask, "sensor", 2048, NULL, 2, NULL);
  xTaskCreate(displayTask, "display", 4096, NULL, 1, NULL);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}
