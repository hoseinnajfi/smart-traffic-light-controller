#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// 3 x 74HC595
#define PIN_DATA  23
#define PIN_CLOCK 18
#define PIN_LATCH 5

#define BTN_PED   4
#define SW_NIGHT  19

// order everywhere: north, east, south, west
const int BTN_EM[4]  = { 25, 26, 27, 14 };
const int CAR_PIN[4] = { 34, 35, 32, 33 };
const char DIR[] = "NESW";

#define MAX_CARS   20
#define T_LEFT     5000
#define T_YELLOW   3000
#define T_ALLRED   1500
#define T_WALK     7000
#define T_WALK_END 4000
#define T_EMERG    8000

// green mask: bit 0-3 straight, bit 4-7 left turn, bit 8 pedestrians
#define WALK 0x100
const uint16_t PHASE[4] = { 0x05, 0x50, 0x0A, 0xA0 };
const char *PHASE_NAME[4] = { "N-S STRAIGHT", "N-S LEFT", "E-W STRAIGHT", "E-W LEFT" };

enum State { GREEN, YELLOW, ALLRED, NIGHT };

struct Plan {
  uint16_t mask;
  int phase;      // -1 if it is not a normal phase
  int em;         // -1 if no emergency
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
Plan cur = { 0, -1, -1, false };
Plan nxt = { 0, -1, -1, false };
int lastPhase = 3;
uint32_t since = 0, duration = T_ALLRED;
uint8_t emPending = 0;
bool pedPending = false;

void IRAM_ATTR onButton(void *arg) {
  int id = (int)(intptr_t)arg;    // 0-3 emergency, 4 pedestrian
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
  for (int d = 0; d < 4; d++)
    if (emPending & (1 << d)) return { (uint16_t)(0x11 << d), -1, d, false };
  if (pedPending && cur.mask != WALK) return { WALK, -1, -1, false };
  if (digitalRead(SW_NIGHT) == LOW) return { 0, -1, -1, true };
  int p = (lastPhase + 1) % 4;
  return { PHASE[p], p, -1, false };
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
  } else if (cur.em >= 0) {
    emPending &= ~(1 << cur.em);
    enter(GREEN, T_EMERG);
    Serial.printf("EMERGENCY %c\n", DIR[cur.em]);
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
      if (cur.em >= 0 && (emPending & (1 << cur.em))) {   // same side again
        emPending &= ~(1 << cur.em);
        since = millis();
      } else if (timeUp || (emPending && cur.em < 0)) {
        leave();
      }
      break;
    case YELLOW:
      if (timeUp) enter(ALLRED, T_ALLRED);
      break;
    case ALLRED:
      if (!timeUp) break;
      // an ambulance may have arrived while we were waiting
      if (emPending && nxt.em < 0 && !(cur.mask & nxt.mask)) nxt = choose();
      startNext();
      break;
    case NIGHT:
      if (emPending || pedPending || digitalRead(SW_NIGHT) == HIGH) leave();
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
    if (cur.night && state == NIGHT) {
      y = main && blink;
      r = !main && blink;
    } else if (cur.night && state == YELLOW && main) {
      y = true;
      r = false;
    }
    out |= (uint32_t)(r | y << 1 | g << 2 | l << 3) << (d * 4);
  }

  bool walkEnd = ending & WALK;
  bool walk = (green & WALK) || (walkEnd && blink);
  bool stop = !(green & WALK) && !walkEnd;
  out |= (uint32_t)(stop | walk << 1) << 16;
  if (state == GREEN && cur.em >= 0 && blink) out |= 1UL << 18;

  digitalWrite(PIN_LATCH, LOW);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out >> 16);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out >> 8);
  shiftOut(PIN_DATA, PIN_CLOCK, MSBFIRST, out);
  digitalWrite(PIN_LATCH, HIGH);
}

void updateStatus() {
  int left = state == NIGHT ? 0 : (int)(duration - (millis() - since) + 999) / 1000;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (state == YELLOW) strcpy(shared.title, "CHANGING");
  else if (state == ALLRED) strcpy(shared.title, "ALL RED");
  else if (state == NIGHT) strcpy(shared.title, "NIGHT MODE");
  else if (cur.em >= 0) snprintf(shared.title, 21, "EMERGENCY %c", DIR[cur.em]);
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
      if (id < 4) emPending |= 1 << id;
      else if (cur.mask != WALK || state == ALLRED) pedPending = true;
    }
    updateState();
    showLights();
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
  for (int i = 0; i < 4; i++) pinMode(BTN_EM[i], INPUT_PULLUP);

  lcd.init();
  lcd.backlight();

  lock = xSemaphoreCreateMutex();
  btnQueue = xQueueCreate(16, sizeof(int));
  nxt = choose();
  since = millis();

  for (int i = 0; i < 4; i++)
    attachInterruptArg(digitalPinToInterrupt(BTN_EM[i]), onButton, (void *)(intptr_t)i, FALLING);
  attachInterruptArg(digitalPinToInterrupt(BTN_PED), onButton, (void *)4, FALLING);

  xTaskCreate(controlTask, "control", 4096, NULL, 3, NULL);
  xTaskCreate(sensorTask, "sensor", 2048, NULL, 2, NULL);
  xTaskCreate(displayTask, "display", 4096, NULL, 1, NULL);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}
