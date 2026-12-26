#include <TM1637Display.h>

// road A = 0 , road B = 1
const int RED[2]    = { 13, 10 };
const int YELLOW[2] = { 12, 9 };
const int GREEN[2]  = { 11, 8 };
// pedestrian crossings, one per road. Each pin drives a green/red pair:
// HIGH = green (walk), LOW = red (wait)
const int PED[2] = { 7, 6 };      // crossing road A, crossing road B

// buttons: pedestrian, night
const int BTN[2] = { 2, 5 };

// countdown displays (Iranian style): one red and one green per road, shared CLK
#define CD_CLK A0
TM1637Display cdRed[2]   = { TM1637Display(CD_CLK, A1), TM1637Display(CD_CLK, A3) };
TM1637Display cdGreen[2] = { TM1637Display(CD_CLK, A2), TM1637Display(CD_CLK, A4) };

const unsigned long T_GREEN = 8000, T_MIN = 4000, T_YELLOW = 2000;
const unsigned long T_WALK = 6000, T_WALK_END = 3000, T_ALLRED = 1000;

enum State { S_GREEN, S_YELLOW, S_WALK, S_WALK_END, S_ALLRED, S_NIGHT };
const char *names[] = { "GREEN", "YELLOW", "WALK", "WALK_END", "ALL_RED", "NIGHT" };

State state = S_ALLRED;
unsigned long since = 0;
int road = 1;
bool pedReq = false, night = false, justWalked = false;

void go(State s) {
  state = s;
  since = millis();
  Serial.print(names[s]);
  if (s == S_GREEN || s == S_YELLOW) Serial.print(road == 0 ? " A" : " B");
  Serial.println();
}

bool pressed(int i) {
  static bool last[2] = { HIGH, HIGH };
  static unsigned long t[2];
  bool now = digitalRead(BTN[i]);
  if (now == last[i] || millis() - t[i] < 50) return false;
  last[i] = now;
  t[i] = millis();
  return now == LOW;
}

void readButtons() {
  if (pressed(0)) pedReq = true;
  if (pressed(1)) night = !night;
}

// called when every light is red
void chooseNext() {
  if (pedReq && !justWalked) {
    pedReq = false;
    justWalked = true;
    go(S_WALK);
  } else if (night) {
    justWalked = false;
    go(S_NIGHT);
  } else {
    road = 1 - road;
    justWalked = false;
    go(S_GREEN);
  }
}

void update() {
  unsigned long t = millis() - since;

  switch (state) {
    case S_GREEN:
      if (t >= T_GREEN || (pedReq && t >= T_MIN)) go(S_YELLOW);
      break;
    case S_YELLOW:
      if (t >= T_YELLOW) go(S_ALLRED);
      break;
    case S_WALK:
      if (t >= T_WALK) go(S_WALK_END);
      break;
    case S_WALK_END:
      if (t >= T_WALK_END) go(S_ALLRED);
      break;
    case S_ALLRED:
      if (t >= T_ALLRED) chooseNext();
      break;
    case S_NIGHT:
      if (!night || pedReq) {
        road = 0;
        go(S_YELLOW);
      }
      break;
  }
}

void showLights() {
  bool blink = (millis() / 500) % 2;

  if (state == S_NIGHT) {         // A (main): blinking yellow, B (minor): blinking red
    digitalWrite(RED[0], LOW);
    digitalWrite(YELLOW[0], blink);
    digitalWrite(GREEN[0], LOW);
    digitalWrite(RED[1], blink);
    digitalWrite(YELLOW[1], LOW);
    digitalWrite(GREEN[1], LOW);
  } else {
    for (int i = 0; i < 2; i++) {
      bool g = state == S_GREEN && road == i;
      bool y = state == S_YELLOW && road == i;
      digitalWrite(GREEN[i], g);
      digitalWrite(YELLOW[i], y);
      digitalWrite(RED[i], !g && !y);
    }
  }

  // Iranian style: people cross a road while that road's cars are stopped,
  // i.e. while the other road is green. The pedestrian button gives everyone a walk.
  for (int i = 0; i < 2; i++) {
    bool walk = state == S_WALK || (state == S_GREEN && road == 1 - i);
    digitalWrite(PED[i], walk);
  }
}

// how long the current state still lasts, if nothing new is pressed
long remaining() {
  long t = millis() - since;
  long d = 0;
  switch (state) {
    case S_GREEN:    d = pedReq ? max((long)T_MIN, t) : T_GREEN; break;
    case S_YELLOW:   d = T_YELLOW; break;
    case S_WALK:     d = T_WALK; break;
    case S_WALK_END: d = T_WALK_END; break;
    case S_ALLRED:   d = T_ALLRED; break;
    default:         return -1;
  }
  return max(d - t, 0L);
}

// ms until road `me` turns green, following the normal cycle (-1 = unknown)
long untilGreen(int me) {
  long acc = remaining();
  if (acc < 0) return -1;
  State s = state;
  int r = road;
  bool ped = pedReq, jw = justWalked;
  for (int i = 0; i < 8; i++) {
    switch (s) {
      case S_GREEN:    s = S_YELLOW;   acc += T_YELLOW;   break;
      case S_YELLOW:   s = S_ALLRED;   acc += T_ALLRED;   break;
      case S_WALK:     s = S_WALK_END; acc += T_WALK_END; break;
      case S_WALK_END: s = S_ALLRED;   acc += T_ALLRED;   break;
      case S_ALLRED:
        if (ped && !jw) { ped = false; jw = true; s = S_WALK; acc += T_WALK; }
        else {
          if (night) return -1;
          r = 1 - r; jw = false;
          if (r == me) return acc;
          s = S_GREEN; acc += T_GREEN;
        }
        break;
      default: return -1;
    }
  }
  return -1;
}

void showNum(TM1637Display &d, int &last, int v) {
  if (v == last) return;          // TM1637 is slow, only write on change
  last = v;
  if (v < 0) d.clear();
  else d.showNumberDec(min(v, 99), false, 2, 2);
}

void showCountdown() {
  static int lastR[2] = { -2, -2 }, lastG[2] = { -2, -2 };
  for (int i = 0; i < 2; i++) {
    int red = -1, green = -1;
    if (state == S_GREEN && road == i) green = (remaining() + 999) / 1000;
    else if (!(state == S_YELLOW && road == i) && state != S_NIGHT) {
      long u = untilGreen(i);
      if (u >= 0) red = (u + 999) / 1000;
    }
    showNum(cdRed[i], lastR[i], red);
    showNum(cdGreen[i], lastG[i], green);
  }
}

void setup() {
  Serial.begin(9600);
  for (int i = 0; i < 2; i++) {
    pinMode(RED[i], OUTPUT);
    pinMode(YELLOW[i], OUTPUT);
    pinMode(GREEN[i], OUTPUT);
  }
  pinMode(PED[0], OUTPUT);
  pinMode(PED[1], OUTPUT);
  for (int i = 0; i < 2; i++) pinMode(BTN[i], INPUT_PULLUP);
  for (int i = 0; i < 2; i++) {
    cdRed[i].setBrightness(7);
    cdGreen[i].setBrightness(7);
    cdRed[i].clear();
    cdGreen[i].clear();
  }
  go(S_ALLRED);
}

void loop() {
  readButtons();
  update();
  showLights();
  showCountdown();
}
