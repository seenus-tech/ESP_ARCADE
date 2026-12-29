/*
  NOVA ARCADE v3.1  -  ESP32 + ST7735 (128x160, portrait) + 2 analog joysticks
  Libraries: Adafruit GFX, Adafruit ST7735 and ST7789
  Controls : stick = move, button = action, HOLD a button 1s = pause
*/
#include <SPI.h>
#include <Preferences.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <math.h>

// ================= HARDWARE =================
#define TFT_CS    5
#define TFT_RST   4
#define TFT_DC    2
#define TFT_CLK   18
#define TFT_MOSI  23
#define J1_X      34
#define J1_Y      35
#define J1_SW     25
#define J2_X      32
#define J2_Y      33
#define J2_SW     26
#define BUZZER_PIN -1                 // set to a free GPIO with a passive buzzer

#define DISPLAY_INIT_TAB INITR_GREENTAB
#define SPI_CLOCK_HZ     26000000     // use 10000000 on noisy breadboards
#define INVERT_PANEL     0
#define INVERT_X         0
#define INVERT_Y         0

// ================= LAYOUT =================
#define SCR_W 128
#define SCR_H 160
#define PX 4          // play area origin
#define PY 22
#define PW 120        // play area size
#define PH 128

#define RGB(r,g,b) ((uint16_t)((((r)&0xF8)<<8)|(((g)&0xFC)<<3)|((b)>>3)))
#define C_BLACK  0x0000
#define C_WHITE  0xFFFF
#define C_PANEL  RGB(22,26,48)
#define C_EDGE   RGB(70,90,150)
#define C_MUTED  RGB(130,140,170)
#define C_CYAN   RGB(40,220,255)
#define C_PINK   RGB(255,60,160)
#define C_GOLD   RGB(255,210,40)
#define C_GREEN  RGB(50,230,110)
#define C_RED    RGB(255,60,60)
#define C_PURPLE RGB(170,90,255)
#define C_ORANGE RGB(255,140,30)
#define C_BLUE   RGB(50,110,255)

// ================= TYPES =================
enum GameId { G_SNAKE, G_SIEGE, G_SWARM, G_DUEL, G_BRICK, G_HOPPER, G_DUNE,
              G_MAZE, G_ROCKS, G_METEOR, G_PRISM, G_MERGE, G_MINES, G_COUNT };
enum ScreenState { S_MENU, S_MODE, S_PLAY, S_PAUSE, S_OVER };
struct Button { uint8_t pin; bool down, raw, pressed, click, longEvt, longDone;
                unsigned long changed, since; };
struct Game { const char* name; uint16_t color; const char* hint;
              void (*init)(); void (*update)(float); void (*draw)(); };
struct Particle { float x, y, vx, vy, life; uint16_t col; };
struct Body { float x, y, vx, vy, r; bool on; };
struct Cell { int8_t x, y; };
struct Walker { int8_t x, y, dx, dy; float t; };
#define SN_W 15
#define SN_H 16
#define SN_MAX (SN_W * SN_H)
struct SnakeState { Cell body[SN_MAX], tail, q[2]; int len, dx, dy, qn; };

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);
GFXcanvas16* cv = nullptr;            // off-screen frame = no flicker
Preferences prefs;

Button b1 = {J1_SW}, b2 = {J2_SW};
ScreenState screen = S_MENU;
int cur = 0, cursorIdx = 0, score = 0, best[G_COUNT] = {0};
bool won = false, newBest = false;
float endTimer = 0, shake = 0, gameTime = 0, menuTime = 0, overTime = 0;
int ox = 0, oy = 0;                   // screen-shake offset
float ax1, ay1, ax2, ay2, ax, ay;     // sticks, and strongest of both
int cx1 = 2048, cy1 = 2048, cx2 = 2048, cy2 = 2048;
bool tapA = false, tapB = false;      // latched until a physics step uses them
const float STEP = 1.0f / 120.0f;

// ---- players: index 0 = stick 1, index 1 = stick 2 ----
bool two = false;                     // 2-player round
int winner = 0, turn = 0, modeSel = 0;
int ps[2];                            // per-player points in versus games
float pax[2], pay[2]; bool ptap[2], pheld[2];
#define C_P1 C_CYAN
#define C_P2 C_PINK

#define MAXP 80
Particle parts[MAXP];

// ================= SOUND =================
void beep(int hz, int ms) {
#if BUZZER_PIN >= 0
  tone(BUZZER_PIN, hz, ms);
#else
  (void)hz; (void)ms;
#endif
}

// ================= INPUT =================
void updateBtn(Button& b, unsigned long now) {
  b.pressed = b.click = b.longEvt = false;
  bool r = digitalRead(b.pin) == LOW;
  if (r != b.raw) { b.raw = r; b.changed = now; }
  if (now - b.changed > 15 && r != b.down) {
    b.down = r;
    if (r) { b.pressed = true; b.since = now; b.longDone = false; }
    else if (!b.longDone) b.click = true;
  }
  if (b.down && !b.longDone && now - b.since > 1000) { b.longDone = b.longEvt = true; }
}
// Ignore a button that is still held when the screen changes
void swallow() { b1.longDone = b2.longDone = true; b1.click = b2.click = false; tapA = tapB = false; }
bool anyClick() { return b1.click || b2.click; }
bool anyLong()  { return b1.longEvt || b2.longEvt; }
bool held()     { return b1.down || b2.down; }

float axis(int pin, int center, bool inv) {
  const float DZ = 350.0f;
  float d = analogRead(pin) - center;
  if (fabsf(d) < DZ) return 0;
  float v = (fabsf(d) - DZ) / (1800.0f - DZ);   // smooth from 0, no jump
  if (v > 1) v = 1;
  if (d < 0) v = -v;
  return inv ? -v : v;
}
float stronger(float a, float b) { return fabsf(a) >= fabsf(b) ? a : b; }
void readSticks() {
  ax1 = axis(J1_X, cx1, INVERT_X); ay1 = axis(J1_Y, cy1, INVERT_Y);
  ax2 = axis(J2_X, cx2, INVERT_X); ay2 = axis(J2_Y, cy2, INVERT_Y);
  ax = stronger(ax1, ax2); ay = stronger(ay1, ay2);
}
void calibrate() {
  long s[4] = {0};
  const int pins[4] = {J1_X, J1_Y, J2_X, J2_Y};
  for (int i = 0; i < 32; i++) { for (int k = 0; k < 4; k++) s[k] += analogRead(pins[k]); delay(2); }
  int* out[4] = {&cx1, &cy1, &cx2, &cy2};
  for (int k = 0; k < 4; k++) { int v = s[k] / 32; *out[k] = (v < 1000 || v > 3100) ? 2048 : v; }
}
// One grid step per flick, auto-repeats when held. dir: 0=left 1=right 2=up 3=down, -1 none
int gridStep(float dt) {
  static int last = -1; static float wait = 0;
  int d = -1;
  if (fabsf(ax) > 0.5f && fabsf(ax) >= fabsf(ay)) d = ax < 0 ? 0 : 1;
  else if (fabsf(ay) > 0.5f) d = ay < 0 ? 2 : 3;
  if (d < 0) { last = -1; return -1; }
  if (d != last) { last = d; wait = 0.28f; return d; }
  wait -= dt;
  if (wait <= 0) { wait = 0.13f; return d; }
  return -1;
}

// ================= MATH & DRAWING =================
float frand(float a, float b) { return a + (b - a) * (random(0, 10001) / 10000.0f); }
float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
bool touching(float x1, float y1, float x2, float y2, float r) {
  float dx = x1 - x2, dy = y1 - y2; return dx * dx + dy * dy < r * r;
}
uint16_t mix(uint16_t a, uint16_t b, float t) {
  t = clampf(t, 0, 1);
  int r = (a >> 11) + (int)(((b >> 11) - (a >> 11)) * t);
  int g = ((a >> 5) & 63) + (int)((((b >> 5) & 63) - ((a >> 5) & 63)) * t);
  int bl = (a & 31) + (int)(((b & 31) - (a & 31)) * t);
  return (r << 11) | (g << 5) | bl;
}
// World coordinates: (0,0) is the top-left of the play area
void rectW(float x, float y, int w, int h, uint16_t c) { cv->fillRect(PX + ox + (int)x, PY + oy + (int)y, w, h, c); }
void boxW(float x, float y, int w, int h, int r, uint16_t c) { cv->fillRoundRect(PX + ox + (int)x, PY + oy + (int)y, w, h, r, c); }
void discW(float x, float y, int r, uint16_t c) { cv->fillCircle(PX + ox + (int)x, PY + oy + (int)y, r, c); }
void ringW(float x, float y, int r, uint16_t c) { cv->drawCircle(PX + ox + (int)x, PY + oy + (int)y, r, c); }
void lineW(float x0, float y0, float x1, float y1, uint16_t c) {
  cv->drawLine(PX + ox + (int)x0, PY + oy + (int)y0, PX + ox + (int)x1, PY + oy + (int)y1, c);
}
void triW(float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c) {
  cv->fillTriangle(PX + ox + (int)x0, PY + oy + (int)y0, PX + ox + (int)x1, PY + oy + (int)y1,
                   PX + ox + (int)x2, PY + oy + (int)y2, c);
}
// Bevelled 3D tile
void gemW(float x, float y, int w, int h, uint16_t c) {
  boxW(x, y, w, h, 2, mix(c, C_BLACK, 0.45f));
  boxW(x, y, w - 1, h - 1, 2, c);
  rectW(x + 2, y + 1, w - 4, 1, mix(c, C_WHITE, 0.65f));
}
// Soft additive light, written straight into the frame buffer
void glow(float wx, float wy, int r, uint16_t c, float power = 0.55f) {
  uint16_t* buf = cv->getBuffer();
  int gx = PX + ox + (int)wx, gy = PY + oy + (int)wy;
  for (int y = -r; y <= r; y++) {
    int sy = gy + y; if (sy < 0 || sy >= SCR_H) continue;
    for (int x = -r; x <= r; x++) {
      int sx = gx + x; if (sx < 0 || sx >= SCR_W) continue;
      int d = x * x + y * y; if (d > r * r) continue;
      float k = power * (1.0f - (float)d / (r * r + 1));
      uint16_t o = buf[sy * SCR_W + sx];
      int R = min(31, (o >> 11) + (int)((c >> 11) * k));
      int G = min(63, ((o >> 5) & 63) + (int)(((c >> 5) & 63) * k));
      int B = min(31, (o & 31) + (int)((c & 31) * k));
      buf[sy * SCR_W + sx] = (R << 11) | (G << 5) | B;
    }
  }
}
void gradient(uint16_t top, uint16_t bottom) {
  for (int y = 0; y < PH; y++) cv->drawFastHLine(PX, PY + y, PW, mix(top, bottom, y / (float)PH));
}
void stars(float t) {
  for (int i = 0; i < 36; i++) {
    int layer = i % 3;
    int x = (i * 47 + 13) % PW;
    int y = (int)(i * 29 + t * (6 + layer * 10)) % PH;
    cv->drawPixel(PX + x, PY + y, mix(C_EDGE, C_WHITE, layer / 2.0f));
  }
}
void text(int x, int y, const char* s, uint16_t c, int size = 1) {
  cv->setTextSize(size); cv->setTextColor(c); cv->setCursor(x, y); cv->print(s);
}
void centered(int y, const char* s, uint16_t c, int size = 1) {
  int x = (SCR_W - (int)strlen(s) * 6 * size) / 2;
  text(x + 1, y + 1, s, C_BLACK, size); text(x, y, s, c, size);
}

// ================= EFFECTS =================
void burst(float x, float y, uint16_t col, int n = 14, float speed = 55) {
  for (int i = 0; i < MAXP && n > 0; i++) {
    if (parts[i].life > 0) continue;
    float a = frand(0, 6.283f), s = frand(speed * 0.3f, speed);
    parts[i] = {x, y, cosf(a) * s, sinf(a) * s, frand(0.25f, 0.6f), col};
    n--;
  }
}
void updateParts(float dt) {
  for (auto& p : parts) if (p.life > 0) {
    p.life -= dt; p.x += p.vx * dt; p.y += p.vy * dt; p.vy += 40 * dt;
  }
}
void drawParts() {
  for (auto& p : parts) if (p.life > 0)
    rectW(p.x, p.y, p.life > 0.25f ? 2 : 1, p.life > 0.25f ? 2 : 1, mix(C_BLACK, p.col, p.life * 3));
}
// Ends the round after a short pause so the explosion is visible
void endGame(bool win) {
  if (endTimer > 0) return;
  endTimer = 0.9f; won = win;
  if (!win) shake = 0.35f;
  beep(win ? 1200 : 140, 250);
}
void addScore(int n) { score = min(99999, score + n); }
int players() { return two ? 2 : 1; }
// First player to crash loses; a same-instant crash is a draw
void versusEnd(bool dead1, bool dead2) {
  if (endTimer > 0 || (!dead1 && !dead2)) return;
  winner = (dead1 && dead2) ? 0 : (dead1 ? 2 : 1);
  shake = 0.35f; endGame(true);
}

// ================= 1. NEON SNAKE (2P: versus) =================
SnakeState snk[2]; Cell snFood; float snAcc, snStep;

bool snOn(const SnakeState& k, int x, int y, int count) {
  for (int i = 0; i < count; i++) if (k.body[i].x == x && k.body[i].y == y) return true;
  return false;
}
void snFoodSpawn() {
  static Cell freeCells[SN_MAX];
  int n = 0;
  for (int y = 0; y < SN_H; y++) for (int x = 0; x < SN_W; x++) {
    if (snOn(snk[0], x, y, snk[0].len) || (two && snOn(snk[1], x, y, snk[1].len))) continue;
    freeCells[n++] = {(int8_t)x, (int8_t)y};
  }
  if (n == 0) { winner = ps[0] == ps[1] ? 0 : (ps[0] > ps[1] ? 1 : 2); endGame(true); return; }
  snFood = freeCells[random(0, n)];
}
void snInit() {
  snAcc = 0; snStep = 0.17f;
  for (int p = 0; p < 2; p++) {
    SnakeState& k = snk[p];
    k.len = 4; k.dx = p ? -1 : 1; k.dy = 0; k.qn = 0;
    int y = two ? (p ? 4 : 11) : 8;
    for (int i = 0; i < k.len; i++) k.body[i] = {(int8_t)(p ? 8 + i : 6 - i), (int8_t)y};
    k.tail = k.body[k.len - 1];
  }
  snFoodSpawn();
}
void snQueue(SnakeState& k, int x, int y) {
  if (k.qn >= 2) return;
  int lx = k.qn ? k.q[k.qn - 1].x : k.dx, ly = k.qn ? k.q[k.qn - 1].y : k.dy;
  if ((x == lx && y == ly) || (x == -lx && y == -ly)) return;
  k.q[k.qn++] = {(int8_t)x, (int8_t)y};
}
void snUpdate(float dt) {
  int n = players();
  for (int p = 0; p < n; p++) {
    if (fabsf(pax[p]) > 0.35f && fabsf(pax[p]) >= fabsf(pay[p])) snQueue(snk[p], pax[p] < 0 ? -1 : 1, 0);
    else if (fabsf(pay[p]) > 0.35f) snQueue(snk[p], 0, pay[p] < 0 ? -1 : 1);
  }
  snStep = max(0.075f, 0.17f - (ps[0] + ps[1]) * 0.004f);
  snAcc += dt;
  if (snAcc < snStep) return;
  snAcc -= snStep;
  Cell next[2]; bool ate[2] = {false, false}, dead[2] = {false, false};
  for (int p = 0; p < n; p++) {
    SnakeState& k = snk[p];
    if (k.qn) { k.dx = k.q[0].x; k.dy = k.q[0].y; k.q[0] = k.q[1]; k.qn--; }
    next[p] = {(int8_t)(k.body[0].x + k.dx), (int8_t)(k.body[0].y + k.dy)};
    ate[p] = next[p].x == snFood.x && next[p].y == snFood.y;
  }
  for (int p = 0; p < n; p++) {       // both move at once, so judge both first
    int x = next[p].x, y = next[p].y;
    dead[p] = x < 0 || y < 0 || x >= SN_W || y >= SN_H;
    for (int o = 0; o < n; o++) dead[p] |= snOn(snk[o], x, y, snk[o].len - (ate[o] ? 0 : 1));
  }
  if (two && next[0].x == next[1].x && next[0].y == next[1].y) dead[0] = dead[1] = true;
  if (dead[0] || dead[1]) {
    for (int p = 0; p < n; p++) if (dead[p]) burst(snk[p].body[0].x * 8 + 4, snk[p].body[0].y * 8 + 4, p ? C_P2 : C_GREEN, 30);
    if (two) versusEnd(dead[0], dead[1]); else endGame(false);
    return;
  }
  bool eaten = false;
  for (int p = 0; p < n; p++) {
    SnakeState& k = snk[p];
    k.tail = k.body[k.len - 1];
    if (ate[p] && k.len < SN_MAX) k.len++;
    for (int i = k.len - 1; i > 0; i--) k.body[i] = k.body[i - 1];
    k.body[0] = next[p];
    if (ate[p]) { eaten = true; ps[p]++; addScore(10); burst(next[p].x * 8 + 4, next[p].y * 8 + 4, C_GOLD); beep(880, 40); }
  }
  if (eaten) snFoodSpawn();
}
void snakeDraw(const SnakeState& k, uint16_t headC, uint16_t tailC) {
  float t = endTimer > 0 ? 1.0f : clampf(snAcc / snStep, 0, 1);
  float hx = 0, hy = 0;
  for (int i = k.len - 1; i >= 0; i--) {
    Cell from = (i == k.len - 1) ? k.tail : k.body[i + 1], to = k.body[i];
    float x = (from.x + (to.x - from.x) * t) * 8 + 4, y = (from.y + (to.y - from.y) * t) * 8 + 4;
    uint16_t c = mix(headC, tailC, i / (float)k.len);
    discW(x, y, 3, c);
    discW((x + to.x * 8 + 4) / 2, (y + to.y * 8 + 4) / 2, 3, c);
    if (i == 0) { hx = x; hy = y; }
  }
  glow(hx, hy, 8, headC, 0.35f);
  rectW(hx + k.dx * 2 - abs(k.dy) * 2, hy + k.dy * 2 - abs(k.dx) * 2, 1, 1, C_BLACK);
  rectW(hx + k.dx * 2 + abs(k.dy) * 2, hy + k.dy * 2 + abs(k.dx) * 2, 1, 1, C_BLACK);
}
void snDraw() {
  for (int y = 0; y < SN_H; y++) for (int x = 0; x < SN_W; x++)
    rectW(x * 8, y * 8, 8, 8, ((x + y) & 1) ? RGB(12,22,38) : RGB(9,16,30));
  float fx = snFood.x * 8 + 4, fy = snFood.y * 8 + 4;
  glow(fx, fy, 9 + (int)(2 * sinf(gameTime * 6)), C_RED);
  discW(fx, fy, 3, C_RED); rectW(fx - 1, fy - 2, 1, 1, C_WHITE); rectW(fx, fy - 5, 2, 2, C_GREEN);
  snakeDraw(snk[0], C_GREEN, C_CYAN);
  if (two) snakeDraw(snk[1], C_P2, C_PURPLE);
}

// ================= 2/3. STAR SIEGE & HAWK SWARM (shooters) =================
#define SH_ROWS 4
#define SH_COLS 7
struct Foe { bool alive, diving; float x, y, vx; };
Foe foes[SH_ROWS][SH_COLS];
Body shots[10], bombs[8];
float shipX[2], fireCd[2], formX, formY, formDir, bombCd, diveCd;
int lives, wave;

void shWave() {
  formX = 6; formY = 8; formDir = 1;
  for (int r = 0; r < SH_ROWS; r++) for (int c = 0; c < SH_COLS; c++)
    foes[r][c] = {true, false, formX + c * 15, formY + r * 12, 0};
  for (auto& s : shots) s.on = false;
  for (auto& b : bombs) b.on = false;
}
void shInit() {
  shipX[0] = two ? 35 : 60; shipX[1] = 85; fireCd[0] = fireCd[1] = 0;
  bombCd = 1.5f; diveCd = 2; lives = two ? 5 : 3; wave = 1; shWave();
}
void shHitShip(int p) {
  burst(shipX[p], 119, p ? C_P2 : C_P1, 25); shake = 0.3f; beep(160, 120);
  for (auto& b : bombs) b.on = false;
  if (--lives <= 0) endGame(false);
}
void shooterUpdate(float dt, bool swarm) {
  bombCd -= dt; diveCd -= dt;
  for (int p = 0; p < players(); p++) {
    shipX[p] = clampf(shipX[p] + pax[p] * 95 * dt, 6, 114);
    fireCd[p] -= dt;
    if (fireCd[p] <= 0)               // auto-fire
      for (auto& s : shots) if (!s.on) { s = {shipX[p], 112, 0, -160, 1, true}; fireCd[p] = 0.24f; beep(1500, 15); break; }
  }
  int alive = 0;
  for (auto& row : foes) for (auto& f : row) alive += f.alive;
  if (alive == 0) { wave++; addScore(100); shWave(); return; }
  formX += formDir * (7 + wave * 2 + (28 - alive) * 0.5f) * dt;
  if (formX > 120 - SH_COLS * 15 + 9) { formDir = -1; if (!swarm) formY += 4; }
  if (formX < 3) { formDir = 1; if (!swarm) formY += 4; }
  for (int r = 0; r < SH_ROWS; r++) for (int c = 0; c < SH_COLS; c++) {
    Foe& f = foes[r][c]; if (!f.alive) continue;
    if (f.diving) {                       // homing dive with limited turn rate
      float tx = shipX[0];
      if (two && fabsf(shipX[1] - f.x) < fabsf(tx - f.x)) tx = shipX[1];
      f.vx = clampf(f.vx + (tx > f.x ? 1 : -1) * 90 * dt, -55, 55);
      f.x = clampf(f.x + f.vx * dt, 3, 117); f.y += (48 + wave * 4) * dt;
      if (f.y > 130) { f.diving = false; f.y = -6; }
    } else { f.x = formX + c * 15 + 3; f.y = formY + r * 12; }
    for (int p = 0; p < players() && f.alive; p++)
      if (touching(f.x, f.y, shipX[p], 119, 8)) { f.alive = false; shHitShip(p); }
    if (f.alive && !swarm && f.y > 108) endGame(false);
  }
  if (bombCd <= 0) {
    bombCd = max(0.3f, 1.2f - wave * 0.08f);
    int c = random(0, SH_COLS);
    for (int r = SH_ROWS - 1; r >= 0; r--) if (foes[r][c].alive) {
      for (auto& b : bombs) if (!b.on) { b = {foes[r][c].x, foes[r][c].y + 4, 0, 55.0f + wave * 4, 1, true}; break; }
      break;
    }
  }
  if (swarm && diveCd <= 0) {
    diveCd = max(0.5f, 1.8f - wave * 0.1f);
    Foe& f = foes[random(0, SH_ROWS)][random(0, SH_COLS)];
    if (f.alive) { f.diving = true; f.vx = 0; }
  }
  for (auto& s : shots) if (s.on) {
    s.y += s.vy * dt; if (s.y < -4) s.on = false;
    for (int r = 0; r < SH_ROWS && s.on; r++) for (auto& f : foes[r])
      if (f.alive && fabsf(s.x - f.x) < 6 && fabsf(s.y - f.y) < 5) {
        f.alive = false; s.on = false; addScore((SH_ROWS - r) * (f.diving ? 20 : 10));
        burst(f.x, f.y, C_ORANGE, 12); beep(500, 30); break;
      }
  }
  for (auto& b : bombs) if (b.on) {
    b.y += b.vy * dt; if (b.y > PH) b.on = false;
    else for (int p = 0; p < players() && b.on; p++)
      if (fabsf(b.x - shipX[p]) < 6 && fabsf(b.y - 119) < 5) { b.on = false; shHitShip(p); }
  }
}
void siegeUpdate(float dt) { shooterUpdate(dt, false); }
void swarmUpdate(float dt) { shooterUpdate(dt, true); }
void drawShip(float x, float y, uint16_t c = C_CYAN) {
  glow(x, y + 6, 5, C_ORANGE, 0.8f);
  triW(x, y - 6, x - 7, y + 5, x + 7, y + 5, c);
  triW(x, y - 6, x - 2, y + 4, x + 2, y + 4, C_WHITE);
}
void shooterDraw(bool swarm) {
  gradient(RGB(4,4,18), swarm ? RGB(36,8,40) : RGB(8,22,48)); stars(gameTime);
  const uint16_t cols[4] = {C_PINK, C_PURPLE, C_GOLD, C_GREEN};
  bool flap = ((int)(gameTime * 4)) & 1;
  for (int r = 0; r < SH_ROWS; r++) for (auto& f : foes[r]) if (f.alive) {
    if (swarm) {
      triW(f.x, f.y, f.x - 6, f.y - (flap ? 4 : 1), f.x - 2, f.y + 3, cols[r]);
      triW(f.x, f.y, f.x + 6, f.y - (flap ? 4 : 1), f.x + 2, f.y + 3, cols[r]);
      discW(f.x, f.y, 2, mix(cols[r], C_WHITE, 0.4f));
    } else {
      boxW(f.x - 5, f.y - 3, 11, 6, 3, cols[r]);
      rectW(f.x - 3, f.y - 1, 2, 2, C_BLACK); rectW(f.x + 2, f.y - 1, 2, 2, C_BLACK);
      rectW(f.x - (flap ? 5 : 3), f.y + 3, 2, 2, cols[r]); rectW(f.x + (flap ? 4 : 2), f.y + 3, 2, 2, cols[r]);
    }
  }
  for (auto& s : shots) if (s.on) { glow(s.x, s.y + 2, 4, C_CYAN); rectW(s.x, s.y, 1, 6, C_WHITE); }
  for (auto& b : bombs) if (b.on) { glow(b.x, b.y, 4, C_RED); discW(b.x, b.y, 1, C_GOLD); }
  if (lives > 0) for (int p = 0; p < players(); p++) drawShip(shipX[p], 119, p ? C_P2 : C_P1);
  for (int i = 0; i < lives; i++) discW(4 + i * 6, 125, 2, C_RED);
}
void siegeDraw() { shooterDraw(false); }
void swarmDraw() { shooterDraw(true); }

// ================= 4. PADDLE DUEL (stick 2 joins as player 2) =================
Body ball;
float p1x, p2x, serve; int pts1, pts2;
void duelServe(int dir) {
  ball = {60, 64, frand(-35, 35), 70.0f * dir, 3, true}; serve = 0.8f;
}
void duelInit() { p1x = p2x = 60; pts1 = pts2 = 0; duelServe(1); }
void paddleHit(float px, int dir) {
  float off = clampf((ball.x - px) / 14.0f, -1, 1);
  float sp = min(150.0f, hypotf(ball.vx, ball.vy) * 1.05f);
  ball.vx = sp * off * 0.8f;                        // aim by contact point
  ball.vy = dir * sqrtf(sp * sp - ball.vx * ball.vx);
  burst(ball.x, ball.y, C_WHITE, 6, 35); beep(700, 20);
}
void duelUpdate(float dt) {
  p1x = clampf(p1x + pax[0] * 100 * dt, 13, 107);
  if (two) p2x = clampf(p2x + pax[1] * 100 * dt, 13, 107);
  else {
    float target = ball.vy < 0 ? ball.x + 5 * sinf(gameTime * 1.7f) : 60;
    p2x = clampf(p2x + clampf((target - p2x) * 6, -62, 62) * dt, 13, 107);
  }
  if (serve > 0) { serve -= dt; return; }
  ball.x += ball.vx * dt; ball.y += ball.vy * dt;
  if (ball.x < 3) { ball.x = 3; ball.vx = fabsf(ball.vx); }
  if (ball.x > 117) { ball.x = 117; ball.vx = -fabsf(ball.vx); }
  if (ball.vy > 0 && ball.y >= 115 && ball.y < 120 && fabsf(ball.x - p1x) < 15) { paddleHit(p1x, -1); addScore(5); }
  if (ball.vy < 0 && ball.y <= 13 && ball.y > 8 && fabsf(ball.x - p2x) < 15) paddleHit(p2x, 1);
  if (ball.y > 130) { pts2++; ps[1] = pts2; shake = 0.2f; if (pts2 >= 7) { winner = 2; endGame(two); } else duelServe(1); }
  if (ball.y < -2) { pts1++; ps[0] = pts1; addScore(50); if (pts1 >= 7) { winner = 1; endGame(true); } else duelServe(-1); }
}
void duelDraw() {
  gradient(RGB(30,6,36), RGB(4,24,40));
  for (int x = 2; x < PW; x += 8) rectW(x, 63, 4, 1, C_EDGE);
  ringW(60, 64, 18, C_EDGE);
  char s[4];
  snprintf(s, 4, "%d", pts2); text(PX + 6, PY + 45, s, C_PINK, 2);
  snprintf(s, 4, "%d", pts1); text(PX + 6, PY + 70, s, C_CYAN, 2);
  glow(p2x, 9, 12, C_PINK, 0.4f); gemW(p2x - 12, 6, 25, 5, C_PINK);
  glow(p1x, 119, 12, C_CYAN, 0.4f); gemW(p1x - 12, 117, 25, 5, C_CYAN);
  glow(ball.x, ball.y, 9, C_GOLD); discW(ball.x, ball.y, 3, C_WHITE);
}

// ================= 5. BRICK BUSTER =================
#define BR_R 6
#define BR_C 8
uint8_t bricks[BR_R][BR_C];
bool stuck; float padX[2];
void brWave() {
  for (int r = 0; r < BR_R; r++) for (int c = 0; c < BR_C; c++) bricks[r][c] = (r < 2 && wave > 1) ? 2 : 1;
  stuck = true; ball = {padX[0], 112, 0, 0, 2, true};
}
void brInit() { padX[0] = two ? 30 : 60; padX[1] = 90; lives = 3; wave = 1; brWave(); }
void brUpdate(float dt) {
  if (!two) padX[0] = clampf(padX[0] + pax[0] * 115 * dt, 13, 107);
  else {                               // each player guards one half
    padX[0] = clampf(padX[0] + pax[0] * 115 * dt, 13, 47);
    padX[1] = clampf(padX[1] + pax[1] * 115 * dt, 73, 107);
  }
  if (stuck) {
    ball.x = padX[0]; ball.y = 113;
    if (tapA || tapB) { stuck = false; ball.vx = frand(-35, 35); ball.vy = -(78.0f + min(wave, 6) * 8); beep(600, 30); }
    return;
  }
  ball.x += ball.vx * dt; ball.y += ball.vy * dt;
  if (ball.x < 2) { ball.x = 2; ball.vx = fabsf(ball.vx); }
  if (ball.x > 118) { ball.x = 118; ball.vx = -fabsf(ball.vx); }
  if (ball.y < 2) { ball.y = 2; ball.vy = fabsf(ball.vy); }
  for (int p = 0; p < players(); p++)
    if (ball.vy > 0 && ball.y >= 115 && ball.y < 120 && fabsf(ball.x - padX[p]) < 15) paddleHit(padX[p], -1);
  if (ball.y > 130) {
    if (--lives <= 0) endGame(false); else { stuck = true; shake = 0.25f; }
    return;
  }
  int left = 0; bool bounced = false;
  for (int r = 0; r < BR_R; r++) for (int c = 0; c < BR_C; c++) {
    if (!bricks[r][c]) continue;
    float x = c * 15 + 1, y = 14 + r * 8;
    float nx = clampf(ball.x, x, x + 13), ny = clampf(ball.y, y, y + 6);
    if (!bounced && touching(ball.x, ball.y, nx, ny, 2.5f)) {
      float ox_ = min(ball.x - x, x + 13 - ball.x), oy_ = min(ball.y - y, y + 6 - ball.y);
      if (ox_ < oy_) ball.vx = ball.x < x + 6.5f ? -fabsf(ball.vx) : fabsf(ball.vx);
      else ball.vy = ball.y < y + 3 ? -fabsf(ball.vy) : fabsf(ball.vy);
      bounced = true; bricks[r][c]--; addScore(10);
      burst(x + 7, y + 3, C_GOLD, 7, 40); beep(900 - r * 60, 20);
    }
    if (bricks[r][c]) left++;
  }
  if (!left) { wave++; addScore(200); brWave(); }
}
void brDraw() {
  gradient(RGB(10,10,34), RGB(40,12,44)); stars(gameTime * 0.3f);
  const uint16_t cols[BR_R] = {C_RED, C_ORANGE, C_GOLD, C_GREEN, C_CYAN, C_PURPLE};
  for (int r = 0; r < BR_R; r++) for (int c = 0; c < BR_C; c++) if (bricks[r][c])
    gemW(c * 15 + 1, 14 + r * 8, 14, 7, bricks[r][c] > 1 ? mix(cols[r], C_WHITE, 0.45f) : cols[r]);
  for (int p = 0; p < players(); p++) { glow(padX[p], 119, 12, p ? C_P2 : C_P1, 0.4f); gemW(padX[p] - 12, 117, 25, 5, p ? C_P2 : C_P1); }
  glow(ball.x, ball.y, 7, C_GOLD); discW(ball.x, ball.y, 2, C_WHITE);
  for (int i = 0; i < lives; i++) discW(4 + i * 6, 4, 2, C_RED);
}

// ================= 6/7. SKY HOPPER & DUNE DASH (2P: versus) =================
float hy_[2], hvy[2], gateX[3], gateY[3], speed, dist, coyote[2], jumpBuf[2], obX[3];
int obH[3]; bool gatePassed[3], started;
void hopInit() {
  hy_[0] = 60; hy_[1] = 70; hvy[0] = hvy[1] = 0; started = false;
  for (int i = 0; i < 3; i++) { gateX[i] = 130 + i * 58; gateY[i] = frand(35, 85); gatePassed[i] = false; }
}
float hopX(int p) { return p ? 40 : 28; }
void hopUpdate(float dt) {
  if (ptap[0] || ptap[1]) started = true;
  if (!started) return;                 // wait for first flap
  bool dead[2] = {false, false};
  for (int p = 0; p < players(); p++) {
    if (ptap[p]) { hvy[p] = -105; beep(750, 25); burst(hopX(p) - 3, hy_[p] + 3, C_WHITE, 4, 25); }
    hvy[p] = min(150.0f, hvy[p] + 310 * dt); hy_[p] += hvy[p] * dt;
  }
  float v = min(72.0f, 44 + score * 0.5f);
  for (int i = 0; i < 3; i++) {
    gateX[i] -= v * dt;
    if (gateX[i] < -18) { gateX[i] += 174; gateY[i] = frand(32, 90); gatePassed[i] = false; }
    if (!gatePassed[i] && gateX[i] + 16 < 30) { gatePassed[i] = true; addScore(1); beep(1100, 40); }
    for (int p = 0; p < players(); p++)
      if (hopX(p) + 3 > gateX[i] && hopX(p) - 3 < gateX[i] + 16 && (hy_[p] - 3 < gateY[i] - 23 || hy_[p] + 3 > gateY[i] + 23)) dead[p] = true;
  }
  for (int p = 0; p < players(); p++) {
    if (hy_[p] > 122 || hy_[p] < 2) dead[p] = true;
    if (dead[p]) burst(hopX(p), hy_[p], p ? C_P2 : C_GOLD, 25);
  }
  if (two) versusEnd(dead[0], dead[1]); else if (dead[0]) endGame(false);
}
void hopDraw() {
  gradient(RGB(30,60,160), RGB(250,140,120));
  discW(95, 25, 10, RGB(255,240,200)); glow(95, 25, 18, C_GOLD, 0.35f);
  for (int i = 0; i < 7; i++) discW(fmodf(i * 25 + 150 - fmodf(gameTime * 8, 25), 150) - 12, 126, 14, RGB(60,40,90));
  for (int i = 0; i < 3; i++) {
    int top = gateY[i] - 23, bot = gateY[i] + 23;
    rectW(gateX[i], 0, 16, top, RGB(30,150,130)); rectW(gateX[i] + 2, 0, 3, top, C_GREEN);
    rectW(gateX[i], bot, 16, PH - bot, RGB(30,150,130)); rectW(gateX[i] + 2, bot, 3, PH - bot, C_GREEN);
    gemW(gateX[i] - 2, top - 5, 20, 5, C_GREEN); gemW(gateX[i] - 2, bot, 20, 5, C_GREEN);
  }
  for (int p = 0; p < players(); p++) {
    float x = hopX(p), y = hy_[p];
    discW(x, y, 5, p ? C_P2 : C_GOLD); discW(x + 2, y - 2, 2, C_WHITE); rectW(x + 3, y - 2, 1, 1, C_BLACK);
    triW(x + 4, y, x + 9, y + 2, x + 4, y + 3, C_ORANGE);
    triW(x - 3, y, x - 10, y + (hvy[p] < 0 ? 6 : -4), x, y + 2, C_WHITE);
  }
}
float runX(int p) { return p ? 36 : 18; }
void duneInit() {
  speed = 62; dist = 0;
  for (int p = 0; p < 2; p++) hy_[p] = hvy[p] = coyote[p] = jumpBuf[p] = 0;
  for (int i = 0; i < 3; i++) { obX[i] = 150 + i * 75; obH[i] = random(9, 18); }
}
void duneUpdate(float dt) {             // hy_ = height above ground
  for (int p = 0; p < players(); p++) {
    coyote[p] = (hy_[p] <= 0) ? 0.08f : coyote[p] - dt;
    jumpBuf[p] = (ptap[p] || pay[p] < -0.6f) ? 0.10f : jumpBuf[p] - dt;
    if (jumpBuf[p] > 0 && coyote[p] > 0) { hvy[p] = 148; jumpBuf[p] = coyote[p] = 0; beep(650, 30); }
    float g = 420;
    if (hvy[p] > 0 && !pheld[p] && pay[p] > -0.6f) g = 800;   // short tap = short hop
    if (pay[p] > 0.6f) g = 1100;                              // pull down = fast fall
    hvy[p] -= g * dt; hy_[p] += hvy[p] * dt;
    if (hy_[p] <= 0) { hy_[p] = 0; hvy[p] = 0; }
  }
  speed = min(130.0f, speed + 1.6f * dt);
  dist += speed * dt / 10;
  while (dist >= 1) { dist -= 1; addScore(1); }
  bool dead[2] = {false, false};
  for (int i = 0; i < 3; i++) {
    obX[i] -= speed * dt;
    if (obX[i] < -10) {
      float lastX = max(obX[0], max(obX[1], obX[2]));
      obX[i] = max(130.0f, lastX + speed * 0.75f + random(0, 45)); obH[i] = random(9, 18);
    }
    for (int p = 0; p < players(); p++)
      if (obX[i] < runX(p) + 10 && obX[i] + 7 > runX(p) + 1 && hy_[p] < obH[i] - 2) dead[p] = true;
  }
  for (int p = 0; p < players(); p++) if (dead[p]) burst(runX(p) + 6, 104 - hy_[p], C_ORANGE, 25);
  if (two) versusEnd(dead[0], dead[1]); else if (dead[0]) endGame(false);
}
void duneDraw() {
  gradient(RGB(40,20,70), RGB(255,120,60)); stars(gameTime * 0.1f);
  discW(88, 60, 16, RGB(255,200,90)); glow(88, 60, 26, C_ORANGE, 0.3f);
  float sc = gameTime * speed * 0.15f;
  for (int x = 0; x < PW; x++) { int h = 14 + 9 * sinf((x + sc) * 0.05f) + 4 * sinf((x + sc) * 0.13f); rectW(x, 108 - h, 1, h, RGB(130,60,60)); }
  rectW(0, 108, PW, 20, RGB(190,120,60)); rectW(0, 108, PW, 2, C_GOLD);
  for (int i = 0; i < 12; i++) rectW(fmodf(i * 23 + 1200 - fmodf(gameTime * speed, 120), 120), 113 + (i * 7) % 13, 3, 1, RGB(110,70,40));
  for (int i = 0; i < 3; i++) {
    gemW(obX[i], 108 - obH[i], 7, obH[i], RGB(40,170,90));
    rectW(obX[i] - 2, 112 - obH[i], 2, 4, RGB(40,170,90)); rectW(obX[i] + 7, 110 - obH[i], 2, 4, RGB(40,170,90));
  }
  for (int p = 0; p < players(); p++) {
    float x = runX(p), y = 108 - hy_[p]; int leg = (hy_[p] > 0) ? 0 : ((int)(gameTime * 12 + p) & 1);
    gemW(x, y - 13, 11, 10, p ? C_P2 : C_P1); rectW(x + 5, y - 11, 5, 3, C_BLACK); rectW(x + 7, y - 10, 2, 1, C_WHITE);
    rectW(x + 2 + leg * 2, y - 3, 2, 3, C_WHITE); rectW(x + 8 - leg * 2, y - 3, 2, 3, C_WHITE);
  }
}

// ================= 8. GHOST MAZE =================
#define MZ 15
const char* const MAZE[MZ] = {
  "###############",
  "#......#......#",
  "#.###.....###.#",
  "#.#...###...#.#",
  "#...#.....#...#",
  "###.#.#.#.#.###",
  "#.....#.#.....#",
  "#.###.....###.#",
  "#.....#.#.....#",
  "###.#.#.#.#.###",
  "#...#.....#...#",
  "#.#...###...#.#",
  "#.###.....###.#",
  "#......#......#",
  "###############"};
Walker hero[2], ghosts[3];
bool dots[MZ][MZ]; int wantX[2], wantY[2], dotsLeft; float fright;
bool wall(int x, int y) { return x < 0 || y < 0 || x >= MZ || y >= MZ || MAZE[y][x] == '#'; }
void mzPlace() {
  hero[0] = {7, 10, 0, 0, 0}; hero[1] = {7, 12, 0, 0, 0};
  for (int p = 0; p < 2; p++) wantX[p] = wantY[p] = 0;
  fright = 0;
  ghosts[0] = {1, 1, 0, 0, 0}; ghosts[1] = {13, 1, 0, 0, 0}; ghosts[2] = {7, 2, 0, 0, 0};
}
void mzFill() {
  dotsLeft = 0;
  for (int y = 0; y < MZ; y++) for (int x = 0; x < MZ; x++) {
    dots[y][x] = !wall(x, y) && !(x == 7 && (y == 10 || (two && y == 12))); dotsLeft += dots[y][x];
  }
}
void mzInit() { lives = two ? 4 : 3; wave = 1; mzFill(); mzPlace(); }
float wx_(const Walker& w) { return (w.x + w.dx * w.t) * 8 + 4; }
float wy_(const Walker& w) { return (w.y + w.dy * w.t) * 8 + 4; }
void ghostSteer(Walker& g, int idx) {
  static const int D[4][2] = {{-1,0},{1,0},{0,-1},{0,1}};
  int bx = 0, by = 0; float bestV = 1e9;
  for (auto& d : D) {
    if (wall(g.x + d[0], g.y + d[1])) continue;
    bool reverse = d[0] == -g.dx && d[1] == -g.dy;
    Walker h = hero[0];                 // chase whoever is closer
    if (two && abs(hero[1].x - g.x) + abs(hero[1].y - g.y) < abs(h.x - g.x) + abs(h.y - g.y)) h = hero[1];
    int tx = h.x + (idx == 1 ? h.dx * 3 : 0), ty = h.y + (idx == 1 ? h.dy * 3 : 0);
    float v = hypotf(g.x + d[0] - tx, g.y + d[1] - ty);
    if (fright > 0) v = -v;
    v += frand(0, idx == 2 ? 12 : 2) + (reverse ? 100 : 0);
    if (v < bestV) { bestV = v; bx = d[0]; by = d[1]; }
  }
  g.dx = bx; g.dy = by;
}
void heroMove(int p, float dt) {
  Walker& h = hero[p];
  if (fabsf(pax[p]) > 0.35f && fabsf(pax[p]) >= fabsf(pay[p])) { wantX[p] = pax[p] < 0 ? -1 : 1; wantY[p] = 0; }
  else if (fabsf(pay[p]) > 0.35f) { wantY[p] = pay[p] < 0 ? -1 : 1; wantX[p] = 0; }
  int wx = wantX[p], wy = wantY[p];
  if (h.t > 0 && wx == -h.dx && wy == -h.dy && (wx || wy)) {   // instant reverse
    h.x += h.dx; h.y += h.dy; h.dx = wx; h.dy = wy; h.t = 1 - h.t;
  }
  if (h.t == 0) {                       // turn only at cell centres (buffered)
    if ((wx || wy) && !wall(h.x + wx, h.y + wy)) { h.dx = wx; h.dy = wy; }
    if (wall(h.x + h.dx, h.y + h.dy)) h.dx = h.dy = 0;
  }
  if (!h.dx && !h.dy) return;
  h.t += 5.2f * dt;
  if (h.t < 1) return;
  h.x += h.dx; h.y += h.dy; h.t = 0;
  if (!dots[h.y][h.x]) return;
  dots[h.y][h.x] = false; dotsLeft--; addScore(2); beep(1000, 8);
  if ((h.x == 1 || h.x == 13) && (h.y == 1 || h.y == 13)) { fright = 6; addScore(20); }
}
void mzUpdate(float dt) {
  if (fright > 0) fright -= dt;
  for (int p = 0; p < players(); p++) heroMove(p, dt);
  if (dotsLeft == 0) { wave++; addScore(200); mzFill(); mzPlace(); return; }
  float gs = min(5.0f, 3.2f + wave * 0.35f) * (fright > 0 ? 0.6f : 1.0f);
  for (int i = 0; i < 3; i++) {
    Walker& g = ghosts[i];
    if (g.t == 0) ghostSteer(g, i);
    g.t += gs * dt;
    if (g.t >= 1) { g.x += g.dx; g.y += g.dy; g.t = 0; }
    for (int p = 0; p < players(); p++) {
      if (!touching(wx_(g), wy_(g), wx_(hero[p]), wy_(hero[p]), 6)) continue;
      if (fright > 0) { burst(wx_(g), wy_(g), C_BLUE); addScore(100); g = {7, 2, 0, 0, 0}; }
      else { burst(wx_(hero[p]), wy_(hero[p]), C_GOLD, 25); shake = 0.3f; if (--lives <= 0) endGame(false); else mzPlace(); return; }
    }
  }
}
void mzDraw() {
  gradient(RGB(4,4,20), RGB(10,4,28));
  for (int y = 0; y < MZ; y++) for (int x = 0; x < MZ; x++) {
    if (wall(x, y)) { boxW(x * 8, y * 8, 8, 8, 2, C_BLUE); boxW(x * 8 + 1, y * 8 + 1, 6, 6, 2, RGB(12,20,70)); }
    else if (dots[y][x]) {
      bool big = (x == 1 || x == 13) && (y == 1 || y == 13);
      if (big) { glow(x * 8 + 4, y * 8 + 4, 6, C_GOLD); discW(x * 8 + 4, y * 8 + 4, 2, C_GOLD); }
      else rectW(x * 8 + 3, y * 8 + 3, 2, 2, RGB(255,220,170));
    }
  }
  const uint16_t cols[3] = {C_RED, C_PINK, C_ORANGE};
  for (int i = 0; i < 3; i++) {
    float x = wx_(ghosts[i]), y = wy_(ghosts[i]);
    uint16_t c = fright > 0 ? (fright < 1.5f && ((int)(gameTime * 8) & 1) ? C_WHITE : C_PURPLE) : cols[i];
    discW(x, y - 1, 3, c); rectW(x - 3, y - 1, 7, 4, c); rectW(x - 2, y + 3, 1, 1, c); rectW(x + 2, y + 3, 1, 1, c);
    rectW(x - 2, y - 2, 2, 2, C_WHITE); rectW(x + 1, y - 2, 2, 2, C_WHITE);
  }
  for (int p = 0; p < players(); p++) {  // lantern robots
    float x = wx_(hero[p]), y = wy_(hero[p]); uint16_t c = p ? C_GREEN : C_CYAN;
    glow(x, y, 9, c, 0.45f); gemW(x - 3, y - 3, 7, 7, c);
    rectW(x - 1 + hero[p].dx, y - 1 + hero[p].dy, 3, 2, C_BLACK);
  }
  for (int i = 0; i < lives; i++) discW(4 + i * 6, 124, 2, C_CYAN);
}

// ================= 9. ROCK FIELD =================
#define RK 20
Body rocks[RK], ship[2]; float ang[2], safeT[2];
void rkAdd(float x, float y, float r) {
  for (auto& k : rocks) if (!k.on) {
    float a = frand(0, 6.283f), s = frand(12, 22) + (12 - r);
    k = {x, y, cosf(a) * s, sinf(a) * s, r, true}; return;
  }
}
void rkWave() { for (int i = 0; i < min(3 + wave, 7); i++) rkAdd(random(0, 2) ? 6 : 114, frand(0, PH), 11); safeT[0] = safeT[1] = 2; }
void rkInit() {
  for (auto& k : rocks) k.on = false;
  for (auto& s : shots) s.on = false;
  lives = two ? 5 : 3; wave = 1;
  for (int p = 0; p < 2; p++) { ship[p] = {two ? 40.0f + p * 40 : 60.0f, 64, 0, 0, 4, true}; ang[p] = -1.5708f; fireCd[p] = 0; }
  rkWave();
}
void wrap(Body& b) {
  if (b.x < 0) b.x += PW; if (b.x >= PW) b.x -= PW;
  if (b.y < 0) b.y += PH; if (b.y >= PH) b.y -= PH;
}
void rkUpdate(float dt) {
  for (int p = 0; p < players(); p++) {
    Body& h = ship[p];
    ang[p] += pax[p] * 4.2f * dt;
    if (pay[p] < -0.25f) {
      h.vx += cosf(ang[p]) * 95 * -pay[p] * dt; h.vy += sinf(ang[p]) * 95 * -pay[p] * dt;
      if (random(0, 6) == 0) burst(h.x - cosf(ang[p]) * 6, h.y - sinf(ang[p]) * 6, C_ORANGE, 1, 18);
    }
    float drag = 1.0f - 0.55f * dt; h.vx *= drag; h.vy *= drag;
    h.x += h.vx * dt; h.y += h.vy * dt; wrap(h);
    fireCd[p] -= dt; safeT[p] -= dt;
    if (fireCd[p] <= 0)                 // auto-fire
      for (auto& s : shots) if (!s.on) {
        s = {h.x, h.y, cosf(ang[p]) * 130, sinf(ang[p]) * 130, 0.65f, true}; fireCd[p] = 0.25f; beep(1500, 15); break;
      }
  }
  for (auto& s : shots) if (s.on) { s.x += s.vx * dt; s.y += s.vy * dt; wrap(s); s.r -= dt; if (s.r <= 0) s.on = false; }
  int left = 0;
  for (auto& k : rocks) {
    if (!k.on) continue;
    k.x += k.vx * dt; k.y += k.vy * dt; wrap(k); left++;
    for (auto& s : shots) if (s.on && touching(s.x, s.y, k.x, k.y, k.r + 1)) {
      s.on = false; k.on = false; addScore(k.r > 8 ? 20 : (k.r > 5 ? 50 : 100));
      burst(k.x, k.y, C_MUTED, 10); beep(300, 40);
      if (k.r > 4) { float x = k.x, y = k.y, r = k.r * 0.65f; rkAdd(x, y, r); rkAdd(x, y, r); }
      break;
    }
    for (int p = 0; p < players() && k.on; p++) {
      if (safeT[p] > 0 || !touching(k.x, k.y, ship[p].x, ship[p].y, k.r + 3)) continue;
      burst(ship[p].x, ship[p].y, p ? C_P2 : C_P1, 30); shake = 0.35f;
      if (--lives <= 0) { endGame(false); return; }
      ship[p] = {60, 64, 0, 0, 4, true}; safeT[p] = 2.5f;
    }
  }
  if (!left) { wave++; rkWave(); }
}
void rkDraw() {
  gradient(RGB(3,3,14), RGB(14,8,32)); stars(gameTime * 0.2f);
  for (auto& k : rocks) if (k.on) {
    discW(k.x, k.y, k.r, RGB(95,80,75)); discW(k.x - k.r * 0.2f, k.y - k.r * 0.2f, k.r * 0.65f, RGB(135,115,100));
    discW(k.x + k.r * 0.3f, k.y + k.r * 0.2f, k.r * 0.22f, RGB(70,55,55));
  }
  for (auto& s : shots) if (s.on) { glow(s.x, s.y, 4, C_CYAN); rectW(s.x, s.y, 2, 2, C_WHITE); }
  for (int p = 0; p < players(); p++) {
    if (lives <= 0 || (safeT[p] > 0 && !((int)(gameTime * 10) & 1))) continue;
    float c = cosf(ang[p]), s = sinf(ang[p]), x = ship[p].x, y = ship[p].y; uint16_t col = p ? C_P2 : C_P1;
    glow(x, y, 8, col, 0.3f);
    triW(x + c * 7, y + s * 7, x - c * 5 - s * 5, y - s * 5 + c * 5, x - c * 5 + s * 5, y - s * 5 - c * 5, col);
    discW(x, y, 1, C_WHITE);
  }
  for (int i = 0; i < lives; i++) discW(4 + i * 6, 4, 2, C_RED);
}

// ================= 10. METEOR RUSH =================
Body met[14]; float spawnCd, mx_[2], my_[2], mvx[2], mvy[2], survive;
void mtInit() {
  for (auto& m : met) m.on = false;
  for (int p = 0; p < 2; p++) { mx_[p] = two ? 35 + p * 50 : 60; my_[p] = 105; mvx[p] = mvy[p] = 0; }
  spawnCd = 0.5f; survive = 0;
}
void mtUpdate(float dt) {
  float k = min(1.0f, 14 * dt);         // quick but weighted response
  for (int p = 0; p < players(); p++) {
    mvx[p] += (pax[p] * 100 - mvx[p]) * k; mvy[p] += (pay[p] * 80 - mvy[p]) * k;
    mx_[p] = clampf(mx_[p] + mvx[p] * dt, 6, 114); my_[p] = clampf(my_[p] + mvy[p] * dt, 20, 120);
  }
  survive += dt;
  if (survive >= 0.1f) { survive -= 0.1f; addScore(1); }
  spawnCd -= dt;
  if (spawnCd <= 0) {
    spawnCd = max(0.18f, 0.6f - gameTime * 0.007f);
    for (auto& m : met) if (!m.on) {
      m = {frand(4, 116), -8, frand(-12, 12), frand(45, 75) + min(70.0f, gameTime), frand(3, 6), true}; break;
    }
  }
  bool dead[2] = {false, false};
  for (auto& m : met) if (m.on) {
    m.x += m.vx * dt; m.y += m.vy * dt;
    if (m.y > PH + 8) m.on = false;
    else for (int p = 0; p < players(); p++) if (touching(m.x, m.y, mx_[p], my_[p], m.r + 3)) dead[p] = true;
  }
  for (int p = 0; p < players(); p++) if (dead[p]) burst(mx_[p], my_[p], p ? C_P2 : C_P1, 30);
  if (two) versusEnd(dead[0], dead[1]); else if (dead[0]) endGame(false);
}
void mtDraw() {
  gradient(RGB(6,4,24), RGB(50,10,30)); stars(gameTime * 3);
  for (auto& m : met) if (m.on) {
    glow(m.x - m.vx * 0.08f, m.y - m.vy * 0.08f, m.r + 4, C_ORANGE, 0.6f);
    discW(m.x, m.y, m.r, RGB(120,70,50)); discW(m.x - 1, m.y + 1, m.r / 2, C_ORANGE);
  }
  for (int p = 0; p < players(); p++) drawShip(mx_[p], my_[p], p ? C_P2 : C_P1);
}

// ================= 11. PRISM BURST (match 3+ touching orbs) =================
#define PR_W 7
#define PR_H 9
uint8_t pr[PR_H][PR_W], orbNow, orbNext;
int orbX, orbY, chain; float fallT, popT;
const uint16_t ORB[5] = {0, C_RED, C_GREEN, C_BLUE, C_GOLD};
void prNew() {
  orbNow = orbNext; orbNext = random(1, 5); orbX = PR_W / 2; orbY = 0; fallT = 0; chain = 0;
  if (pr[0][orbX]) endGame(false);
}
void prInit() { memset(pr, 0, sizeof(pr)); orbNext = random(1, 5); popT = 0; prNew(); }
int prGroup(int x, int y, uint8_t col, bool* seen, int* out, int n) {
  if (x < 0 || y < 0 || x >= PR_W || y >= PR_H || seen[y * PR_W + x] || pr[y][x] != col) return n;
  seen[y * PR_W + x] = true; out[n++] = y * PR_W + x;
  n = prGroup(x + 1, y, col, seen, out, n); n = prGroup(x - 1, y, col, seen, out, n);
  n = prGroup(x, y + 1, col, seen, out, n); return prGroup(x, y - 1, col, seen, out, n);
}
bool prClear() {
  bool seen[PR_W * PR_H] = {false}, any = false; int out[PR_W * PR_H];
  for (int y = 0; y < PR_H; y++) for (int x = 0; x < PR_W; x++) {
    if (!pr[y][x] || seen[y * PR_W + x]) continue;
    int n = prGroup(x, y, pr[y][x], seen, out, 0);
    if (n < 3) continue;
    any = true; addScore(n * 10 * (chain + 1));
    for (int i = 0; i < n; i++) {
      int cx = out[i] % PR_W, cy = out[i] / PR_W;
      burst(cx * 13 + 21, cy * 13 + 13, ORB[pr[cy][cx]], 6, 40); pr[cy][cx] = 0;
    }
  }
  for (int x = 0; x < PR_W; x++) {      // gravity
    int w = PR_H - 1;
    for (int y = PR_H - 1; y >= 0; y--) if (pr[y][x]) { uint8_t v = pr[y][x]; pr[y][x] = 0; pr[w--][x] = v; }
  }
  if (any) { chain++; beep(700 + chain * 200, 60); }
  return any;
}
void prUpdate(float dt) {
  if (popT > 0) { popT -= dt; if (popT <= 0) { if (prClear()) popT = 0.25f; else prNew(); } return; }
  int d = gridStep(dt);
  if (d == 0 && orbX > 0 && !pr[orbY][orbX - 1]) orbX--;
  if (d == 1 && orbX < PR_W - 1 && !pr[orbY][orbX + 1]) orbX++;
  if (tapA || tapB) { uint8_t t = orbNow; orbNow = orbNext; orbNext = t; beep(500, 20); }
  fallT += dt * (ay > 0.5f ? 9 : 1);
  if (fallT < max(0.18f, 0.6f - score * 0.0002f)) return;
  fallT = 0;
  if (orbY + 1 < PR_H && !pr[orbY + 1][orbX]) orbY++;
  else { pr[orbY][orbX] = orbNow; popT = 0.12f; }
}
void orbDraw(float x, float y, uint16_t c) {
  discW(x, y, 6, mix(c, C_BLACK, 0.4f)); discW(x - 1, y - 1, 4, c); discW(x - 2, y - 2, 1, C_WHITE);
}
void prDraw() {
  gradient(RGB(12,8,36), RGB(4,30,44));
  boxW(14, 6, 93, 119, 4, RGB(6,8,20));
  for (int y = 0; y < PR_H; y++) for (int x = 0; x < PR_W; x++) if (pr[y][x]) orbDraw(x * 13 + 21, y * 13 + 13, ORB[pr[y][x]]);
  if (popT <= 0) { glow(orbX * 13 + 21, orbY * 13 + 13, 11, ORB[orbNow], 0.4f); orbDraw(orbX * 13 + 21, orbY * 13 + 13, ORB[orbNow]); }
  text(PX + 108, PY + 8, "NX", C_MUTED); orbDraw(114, 24, ORB[orbNext]);
}

// ================= 12. MERGE TILES =================
int tiles[4][4];
void mgAdd() {
  int e[16], n = 0;
  for (int i = 0; i < 16; i++) if (!tiles[i / 4][i % 4]) e[n++] = i;
  if (n) { int i = e[random(0, n)]; tiles[i / 4][i % 4] = random(0, 10) ? 1 : 2; }
}
void mgInit() { memset(tiles, 0, sizeof(tiles)); mgAdd(); mgAdd(); }
bool mgMove(int d) {
  bool moved = false;
  for (int l = 0; l < 4; l++) {
    int* p[4];
    for (int i = 0; i < 4; i++) {
      int j = (d == 1 || d == 3) ? 3 - i : i;
      p[i] = (d < 2) ? &tiles[l][j] : &tiles[j][l];
    }
    int out[4] = {0}, n = 0; bool canMerge = false;
    for (int i = 0; i < 4; i++) {
      int v = *p[i]; if (!v) continue;
      if (canMerge && out[n - 1] == v) { out[n - 1]++; addScore(1 << min(v + 1, 14)); canMerge = false; }
      else { out[n++] = v; canMerge = true; }
    }
    for (int i = 0; i < 4; i++) { if (*p[i] != out[i]) moved = true; *p[i] = out[i]; }
  }
  return moved;
}
void mgUpdate(float dt) {
  int d = gridStep(dt);
  if (d < 0 || !mgMove(d)) return;
  mgAdd(); beep(600, 20);
  for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
    if (tiles[y][x] >= 11) { endGame(true); return; }
    if (!tiles[y][x] || (x < 3 && tiles[y][x] == tiles[y][x + 1]) || (y < 3 && tiles[y][x] == tiles[y + 1][x])) return;
  }
  endGame(false);
}
void mgDraw() {
  gradient(RGB(30,20,50), RGB(10,30,50));
  boxW(2, 6, 116, 116, 5, RGB(14,16,34));
  const uint16_t cols[11] = {RGB(90,110,160), C_BLUE, C_CYAN, C_GREEN, RGB(150,210,40), C_GOLD,
                             C_ORANGE, C_RED, C_PINK, C_PURPLE, C_WHITE};
  for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
    int X = 5 + x * 28, Y = 9 + y * 28, v = tiles[y][x];
    if (!v) { boxW(X, Y, 26, 26, 3, C_PANEL); continue; }
    gemW(X, Y, 26, 26, cols[min(v, 11) - 1]);
    char s[8]; snprintf(s, sizeof(s), "%d", 1 << min(v, 14));
    text(PX + ox + X + 13 - strlen(s) * 3, PY + oy + Y + 9, s, C_BLACK);
  }
}

// ================= 13. MINE SWEEP =================
#define MN 10
#define MINES_N 14
uint8_t mine[MN][MN], st[MN][MN];   // st: 0 hidden, 1 open, 2 flag
int selX, selY, opened; bool laid;
void miInit() { memset(mine, 0, sizeof(mine)); memset(st, 0, sizeof(st)); selX = selY = 4; opened = 0; laid = false; }
int miCount(int x, int y) {
  int n = 0;
  for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++)
    if (x + i >= 0 && y + j >= 0 && x + i < MN && y + j < MN) n += mine[y + j][x + i];
  return n;
}
void miOpen(int x, int y) {
  if (x < 0 || y < 0 || x >= MN || y >= MN || st[y][x]) return;
  st[y][x] = 1; opened++; addScore(10);
  if (mine[y][x] || miCount(x, y)) return;
  for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) miOpen(x + i, y + j);
}
void miUpdate(float dt) {
  if (two) { ax = pax[turn]; ay = pay[turn]; }   // only the active stick moves
  int d = gridStep(dt);
  if (d == 0) selX = (selX + MN - 1) % MN;
  if (d == 1) selX = (selX + 1) % MN;
  if (d == 2) selY = (selY + MN - 1) % MN;
  if (d == 3) selY = (selY + 1) % MN;
  if (!two && tapB && st[selY][selX] != 1) { st[selY][selX] = st[selY][selX] ? 0 : 2; beep(400, 30); }
  bool open = two ? ptap[turn] : tapA;
  if (!open || st[selY][selX] != 0) return;
  if (!laid) {                          // first reveal is always safe
    laid = true;
    for (int n = 0; n < MINES_N; ) {
      int x = random(0, MN), y = random(0, MN);
      if (mine[y][x] || (abs(x - selX) < 2 && abs(y - selY) < 2)) continue;
      mine[y][x] = 1; n++;
    }
  }
  if (mine[selY][selX]) {
    st[selY][selX] = 1; burst(selX * 12 + 6, selY * 12 + 8, C_RED, 30);
    if (two) versusEnd(turn == 0, turn == 1); else endGame(false);
    return;
  }
  int before = opened;
  miOpen(selX, selY); beep(800, 20);
  ps[turn] += opened - before;
  if (opened >= MN * MN - MINES_N) {
    addScore(max(0, 2000 - (int)gameTime * 5));
    winner = ps[0] == ps[1] ? 0 : (ps[0] > ps[1] ? 1 : 2); endGame(true);
  } else if (two) turn = 1 - turn;
}
void miDraw() {
  gradient(RGB(8,20,34), RGB(20,10,40));
  const uint16_t num[9] = {0, C_CYAN, C_GREEN, C_GOLD, C_ORANGE, C_RED, C_PINK, C_PURPLE, C_WHITE};
  for (int y = 0; y < MN; y++) for (int x = 0; x < MN; x++) {
    int X = x * 12, Y = 2 + y * 12;
    bool show = st[y][x] == 1 || (endTimer > 0 && mine[y][x]);
    if (!show) {
      gemW(X, Y, 11, 11, RGB(70,95,160));
      if (st[y][x] == 2) { triW(X + 3, Y + 2, X + 3, Y + 7, X + 8, Y + 4, C_RED); rectW(X + 3, Y + 2, 1, 8, C_WHITE); }
    } else {
      rectW(X, Y, 11, 11, C_PANEL);
      if (mine[y][x]) { discW(X + 5, Y + 5, 3, C_RED); rectW(X + 4, Y + 4, 1, 1, C_WHITE); }
      else if (int n = miCount(x, y)) { char s[2] = {(char)('0' + n), 0}; text(PX + ox + X + 3, PY + oy + Y + 2, s, num[n]); }
    }
  }
  cv->drawRect(PX + ox + selX * 12 - 1, PY + oy + 1 + selY * 12, 13, 13, two ? (turn ? C_P2 : C_P1) : C_WHITE);
  if (two) text(PX + 30, PY + 121, turn ? "P2 TURN" : "P1 TURN", turn ? C_P2 : C_P1);
  else text(PX, PY + 121, "B1 open   B2 flag", C_MUTED);
}

// ================= ENGINE =================
const Game GAMES[G_COUNT] = {
  {"NEON SNAKE",   C_GREEN,  "Eat, grow, survive", snInit,   snUpdate,    snDraw},
  {"STAR SIEGE",   C_CYAN,   "Auto-fire: just aim",  shInit,   siegeUpdate, siegeDraw},
  {"HAWK SWARM",   C_PINK,   "Dodge the divers",   shInit,   swarmUpdate, swarmDraw},
  {"PADDLE DUEL",  C_PURPLE, "First to 7 wins",    duelInit, duelUpdate,  duelDraw},
  {"BRICK BUSTER", C_ORANGE, "Press to launch",    brInit,   brUpdate,    brDraw},
  {"SKY HOPPER",   C_GOLD,   "Press to flap",      hopInit,  hopUpdate,   hopDraw},
  {"DUNE DASH",    C_ORANGE, "Press to jump",      duneInit, duneUpdate,  duneDraw},
  {"GHOST MAZE",   C_BLUE,   "Collect all lights", mzInit,   mzUpdate,    mzDraw},
  {"ROCK FIELD",   C_MUTED,  "Turn and thrust", rkInit,   rkUpdate,    rkDraw},
  {"METEOR RUSH",  C_RED,    "Stay alive",         mtInit,   mtUpdate,    mtDraw},
  {"PRISM BURST",  C_PINK,   "Match 3, btn swaps", prInit,   prUpdate,    prDraw},
  {"MERGE TILES",  C_GOLD,   "Build 2048",         mgInit,   mgUpdate,    mgDraw},
  {"MINE SWEEP",   C_GREEN,  "B1 open, B2 flag",   miInit,   miUpdate,    miDraw},
};

// 2-player style per game, nullptr = solo only
const char* const TWO[G_COUNT] = {"VERSUS", "CO-OP", "CO-OP", "VERSUS", "CO-OP", "VERSUS", "VERSUS",
                                  "CO-OP", "CO-OP", "VERSUS", nullptr, nullptr, "VERSUS"};
bool isVersus() { return two && TWO[cur] && TWO[cur][0] == 'V'; }

void key(int i, char* k) { snprintf(k, 8, "n%d", i); }
void loadBest() {
  prefs.begin("nova3", false);
  for (int i = 0; i < G_COUNT; i++) { char k[8]; key(i, k); best[i] = prefs.getInt(k, 0); }
  prefs.end();
}
void saveBest() {
  newBest = !two && score > best[cur];   // records are solo only
  if (!newBest) return;
  best[cur] = score;
  prefs.begin("nova3", false); char k[8]; key(cur, k); prefs.putInt(k, score); prefs.end();
}
void startGame(int g) {
  cur = g; winner = turn = 0; ps[0] = ps[1] = 0; score = 0; endTimer = 0; shake = 0; gameTime = 0; won = false;
  for (auto& p : parts) p.life = 0;
  swallow(); GAMES[g].init(); screen = S_PLAY; beep(900, 60);
}
void toMenu() { screen = S_MENU; ox = oy = 0; swallow(); }

void drawHud() {
  cv->fillRect(0, 0, SCR_W, PY, C_PANEL);      // also clips the world
  cv->fillRect(0, PY + PH, SCR_W, SCR_H - PY - PH, C_PANEL);
  cv->fillRect(0, PY, PX, PH, C_PANEL);
  cv->fillRect(PX + PW, PY, SCR_W - PX - PW, PH, C_PANEL);
  cv->drawRect(PX - 1, PY - 1, PW + 2, PH + 2, GAMES[cur].color);
  text(4, 3, GAMES[cur].name, GAMES[cur].color);
  char s[24];
  if (isVersus() && (cur == G_SNAKE || cur == G_DUEL || cur == G_MINES)) {
    snprintf(s, sizeof(s), "P1 %d", ps[0]); text(4, 12, s, cur == G_SNAKE ? C_GREEN : C_P1);
    snprintf(s, sizeof(s), "P2 %d", ps[1]); text(88, 12, s, C_P2);
  } else {
    snprintf(s, sizeof(s), "%05d", score); text(4, 12, s, C_WHITE);
    if (two) text(76, 12, TWO[cur], C_GOLD);
    else { snprintf(s, sizeof(s), "HI %05d", best[cur]); text(76, 12, s, C_MUTED); }
  }
}
void drawGame() {
  ox = oy = 0;
  if (shake > 0) { ox = random(-2, 3); oy = random(-2, 3); }
  cv->fillScreen(C_BLACK);
  GAMES[cur].draw(); drawParts(); drawHud();
  if (screen == S_PLAY && gameTime < 1.5f) centered(PY + 92, GAMES[cur].hint, C_WHITE);
}
void panel(uint16_t edge) {
  cv->fillRoundRect(8, 46, 112, 80, 7, C_PANEL);
  cv->drawRoundRect(8, 46, 112, 80, 7, edge);
  cv->drawRoundRect(9, 47, 110, 78, 6, mix(edge, C_BLACK, 0.5f));
}
void drawMenu() {
  ox = oy = 0;
  cv->fillScreen(RGB(5,5,18));
  gradient(RGB(8,6,30), RGB(34,8,46)); stars(menuTime);
  uint16_t accent = GAMES[cursorIdx].color;
  centered(4, "NOVA ARCADE", mix(C_CYAN, C_PINK, 0.5f + 0.5f * sinf(menuTime * 2)));
  cv->drawFastHLine(10, 15, 108, accent);
  int top = constrain(cursorIdx - 3, 0, G_COUNT - 7);
  for (int i = 0; i < 7; i++) {
    int g = top + i, y = 21 + i * 17; bool sel = g == cursorIdx;
    cv->fillRoundRect(sel ? 4 : 9, y, sel ? 120 : 110, 15, 4, sel ? mix(GAMES[g].color, C_BLACK, 0.55f) : C_PANEL);
    if (sel) cv->drawRoundRect(4, y, 120, 15, 4, GAMES[g].color);
    cv->fillCircle(sel ? 12 : 17, y + 7, sel ? 4 : 2, GAMES[g].color);
    text(sel ? 22 : 25, y + 4, GAMES[g].name, sel ? C_WHITE : C_MUTED);
  }
  char s[24]; snprintf(s, sizeof(s), "BEST %d", best[cursorIdx]);
  centered(143, s, C_GOLD);
  centered(152, "PRESS TO PLAY", C_MUTED);
}

void drawMode() {
  drawMenu();
  panel(GAMES[cursorIdx].color);
  centered(54, GAMES[cursorIdx].name, GAMES[cursorIdx].color);
  for (int i = 0; i < 2; i++) {
    int y = 68 + i * 20;
    if (i == modeSel) cv->fillRoundRect(16, y, 96, 17, 4, mix(GAMES[cursorIdx].color, C_BLACK, 0.5f));
    char s[20]; if (i) snprintf(s, sizeof(s), "2P %s", TWO[cursorIdx]); else snprintf(s, sizeof(s), "1 PLAYER");
    centered(y + 5, s, i == modeSel ? C_WHITE : C_MUTED);
  }
  centered(112, "Hold: back", C_MUTED);
}

// Map sticks and buttons to players. Solo: either stick works.
void mapPlayers() {
  pax[0] = two ? ax1 : ax; pay[0] = two ? ay1 : ay; pax[1] = ax2; pay[1] = ay2;
  ptap[0] = two ? tapA : (tapA || tapB); ptap[1] = two && tapB;
  pheld[0] = two ? b1.down : held(); pheld[1] = two && b2.down;
}

void frame(float dt) {                  // one 120 Hz logic step
  if (shake > 0) shake -= dt;
  updateParts(dt);
  if (endTimer > 0) {
    endTimer -= dt;
    if (endTimer <= 0) { saveBest(); screen = S_OVER; overTime = 0; swallow(); }
    return;
  }
  gameTime += dt;
  mapPlayers();
  GAMES[cur].update(dt);
  tapA = tapB = false;
}

void setup() {
  Serial.begin(115200);
  pinMode(J1_SW, INPUT_PULLUP); pinMode(J2_SW, INPUT_PULLUP);
  analogReadResolution(12);
  SPI.begin(TFT_CLK, -1, TFT_MOSI, TFT_CS);
  tft.initR(DISPLAY_INIT_TAB);
  tft.setSPISpeed(SPI_CLOCK_HZ);
  tft.setRotation(0);
  tft.invertDisplay(INVERT_PANEL);
  tft.fillScreen(C_BLACK);
  cv = new GFXcanvas16(SCR_W, SCR_H);
  if (!cv || !cv->getBuffer()) {
    tft.print("Out of memory");
    while (true) delay(1000);
  }
  cv->setTextWrap(false);
  randomSeed(esp_random());
  loadBest();
  calibrate();                          // keep sticks centred at power-on
}

void loop() {
  static unsigned long lastUs = 0, lastDraw = 0;
  static float acc = 0;
  unsigned long nowUs = micros(), now = millis();
  float dt = min(0.05f, (nowUs - lastUs) * 1e-6f);
  lastUs = nowUs;
  updateBtn(b1, now); updateBtn(b2, now); readSticks();
  menuTime += dt;

  if (screen == S_MENU) {
    int d = gridStep(dt);
    if (d == 2 || d == 0) { cursorIdx = (cursorIdx + G_COUNT - 1) % G_COUNT; beep(1200, 10); }
    if (d == 3 || d == 1) { cursorIdx = (cursorIdx + 1) % G_COUNT; beep(1200, 10); }
    if (anyClick()) {
      if (TWO[cursorIdx]) { screen = S_MODE; swallow(); }
      else { two = false; startGame(cursorIdx); }
    }
  } else if (screen == S_MODE) {
    if (gridStep(dt) >= 0) { modeSel = 1 - modeSel; beep(1200, 10); }
    if (anyLong()) toMenu();
    else if (anyClick()) { two = modeSel == 1; startGame(cursorIdx); }
  } else if (screen == S_PLAY) {
    tapA |= b1.pressed; tapB |= b2.pressed;
    if (anyLong() && endTimer <= 0) { screen = S_PAUSE; swallow(); acc = 0; }
    else {
      acc += dt;
      while (acc >= STEP && screen == S_PLAY) { frame(STEP); acc -= STEP; }
    }
  } else if (screen == S_PAUSE) {       // press=resume, hold=menu
    if (anyLong()) toMenu();
    else if (anyClick()) { screen = S_PLAY; acc = 0; swallow(); }
  } else {
    overTime += dt;
    if (anyLong()) toMenu();
    else if (anyClick() && overTime > 0.4f) startGame(cur);
  }

  if (now - lastDraw < 22) return;      // ~45 fps
  lastDraw = now;
  if (screen == S_MENU) drawMenu();
  else if (screen == S_MODE) drawMode();
  else {
    drawGame();
    if (screen == S_PAUSE) {
      panel(C_GOLD); centered(58, "PAUSED", C_GOLD, 2);
      centered(88, "Press: resume", C_WHITE); centered(104, "Hold: menu", C_MUTED);
    } else if (screen == S_OVER && isVersus()) {
      uint16_t c = winner == 1 ? (cur == G_SNAKE ? C_GREEN : C_P1) : (winner == 2 ? C_P2 : C_GOLD);
      panel(c); centered(62, winner == 0 ? "DRAW!" : (winner == 1 ? "P1 WINS!" : "P2 WINS!"), c, 2);
      centered(98, "Press: rematch", C_WHITE); centered(112, "Hold: menu", C_MUTED);
    } else if (screen == S_OVER) {
      uint16_t c = won ? C_GREEN : C_RED;
      panel(c); centered(54, won ? "YOU WIN!" : "GAME OVER", c, won ? 2 : 1);
      char s[24]; snprintf(s, sizeof(s), "%d", score); centered(73, s, C_WHITE, 2);
      if (newBest) centered(93, "NEW RECORD!", C_GOLD);
      centered(105, "Press: retry", C_WHITE); centered(115, "Hold: menu", C_MUTED);
    }
  }
  tft.drawRGBBitmap(0, 0, cv->getBuffer(), SCR_W, SCR_H);
}
