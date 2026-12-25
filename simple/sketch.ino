// road A = 0 , road B = 1
const int RED[2]    = { 13, 10 };
const int YELLOW[2] = { 12, 9 };
const int GREEN[2]  = { 11, 8 };
const int PED_RED = 7, PED_GREEN = 6;

// buttons: pedestrian, ambulance A, ambulance B, night
const int BTN[4] = { 2, 3, 4, 5 };

const unsigned long T_GREEN = 8000, T_MIN = 4000, T_YELLOW = 2000;
const unsigned long T_WALK = 6000, T_WALK_END = 3000, T_ALLRED = 1000;

enum State { S_GREEN, S_YELLOW, S_WALK, S_WALK_END, S_ALLRED, S_NIGHT };
const char *names[] = { "GREEN", "YELLOW", "WALK", "WALK_END", "ALL_RED", "NIGHT" };

State state = S_ALLRED;
unsigned long since = 0;
int road = 1;
bool emergency = false;
bool emReq[2] = { false, false };
bool pedReq = false, night = false, justWalked = false;

void go(State s) {
  state = s;
  since = millis();
  Serial.print(names[s]);
  if (s == S_GREEN || s == S_YELLOW) Serial.print(road == 0 ? " A" : " B");
  if (s == S_GREEN && emergency) Serial.print(" EMERGENCY");
  Serial.println();
}

bool pressed(int i) {
  static bool last[4] = { HIGH, HIGH, HIGH, HIGH };
  static unsigned long t[4];
  bool now = digitalRead(BTN[i]);
  if (now == last[i] || millis() - t[i] < 50) return false;
  last[i] = now;
  t[i] = millis();
  return now == LOW;
}

void readButtons() {
  if (pressed(0)) pedReq = true;
  if (pressed(1)) emReq[0] = true;
  if (pressed(2)) emReq[1] = true;
  if (pressed(3)) night = !night;
}

// called when every light is red
void chooseNext() {
  if (emReq[0] || emReq[1]) {
    road = emReq[0] ? 0 : 1;
    emReq[road] = false;
    emergency = true;
    justWalked = false;
    go(S_GREEN);
  } else if (pedReq && !justWalked) {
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
  bool anyEm = emReq[0] || emReq[1];

  switch (state) {
    case S_GREEN:
      if (emReq[road]) {          // already green, just keep it
        emReq[road] = false;
        emergency = true;
        go(S_GREEN);
      } else if (t >= T_GREEN || (!emergency && (anyEm || (pedReq && t >= T_MIN)))) {
        emergency = false;
        go(S_YELLOW);
      }
      break;
    case S_YELLOW:
      if (t >= T_YELLOW) go(S_ALLRED);
      break;
    case S_WALK:
      if (t >= T_WALK || anyEm) go(S_WALK_END);
      break;
    case S_WALK_END:
      if (t >= T_WALK_END) go(S_ALLRED);
      break;
    case S_ALLRED:
      if (t >= T_ALLRED) chooseNext();
      break;
    case S_NIGHT:
      if (!night || anyEm || pedReq) {
        road = 0;
        go(S_YELLOW);
      }
      break;
  }
}

void showLights() {
  bool blink = (millis() / 500) % 2;

  if (state == S_NIGHT) {         // A: blinking yellow, B: blinking red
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

  bool walk = state == S_WALK || (state == S_WALK_END && blink);
  digitalWrite(PED_GREEN, walk);
  digitalWrite(PED_RED, state != S_WALK && state != S_WALK_END);
}

void setup() {
  Serial.begin(9600);
  for (int i = 0; i < 2; i++) {
    pinMode(RED[i], OUTPUT);
    pinMode(YELLOW[i], OUTPUT);
    pinMode(GREEN[i], OUTPUT);
  }
  pinMode(PED_RED, OUTPUT);
  pinMode(PED_GREEN, OUTPUT);
  for (int i = 0; i < 4; i++) pinMode(BTN[i], INPUT_PULLUP);
  go(S_ALLRED);
}

void loop() {
  readButtons();
  update();
  showLights();
}
