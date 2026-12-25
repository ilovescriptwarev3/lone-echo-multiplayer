// Playing with mouse and keyboard (included by fakehmd.c; only without a headset).
//
// The mouse looks around, W A S D / Space / Shift fly, the right mouse button stretches the right hand out to where you
// look (pointing finger), with the left button as well it closes and grabs. Moving goes through the game's own "set the
// player's speed" (RVA 0x518320), so walls and everything else work as usual. Tools: RVA 0x59bee0 (tool manager, 0, slot),
// which checks itself whether that tool is there yet; 0x59bfd0 (manager, 0, 0, no name) puts them away.

#define DESK_SPEED 2.4f        // m/s
#define DESK_FAST 5.5f
// The place that touches is 2.5 cm right of the hand, 4.2 cm below and 8 cm in front of it (measured with a button of the holo-table)
#define POINT_UP 0.0416f
#define POINT_LEFT 0.025f
#define POINT_AHEAD 0.08f
#define TALK_WAIT 0.25     // s: the hand is up before the dialogue window opens above it, so it always opens in the same place
static struct {
    int on, look, freeMouse, inMenu;
    float want[3];             // where to: right, up, forward (-1..1)
    int fast, moving;
    float reach[2];            // how far the hand is stretched out, m
    float hand[2][3], pitch[2], yaw[2];    // smoothed: in the frame of the head
    int handInit;
    int point, grab, grabLeft, fire, thrust[2], talk, arm;
    double talkT;
    volatile LONG pick;        // line of the dialogue window + 1
    int poke;                  // topics ("Speak to ...") are not in the game's list of answers: the finger pokes that line
    double pokeT;
    float armYaw, armPitch;
    float talkYaw, talkPitch;  // where we looked when the window opened (it stays there)
    struct { int on, locked, close, pass, near_; double t; float d, wall, side, yaw, pitch; } sweep[2];
    volatile LONG wheel;
    double pointT, restT;
    int snap, snapId;          // the finger goes to the button nearest to the crosshair and stays there
    float snapAt[3], snapD;    // where that is, how far out the fingertip is on the way
    float pointD;              // the pointing finger goes forward by itself, so holding it on a button presses it
    LONG tool;                 // slot + 1, 100 = put away
    // The game only learns which hand has the scanner when the button on that hand is pressed; without that the names of scanned
    // things never appear. So the left finger presses it once (which puts the scanner away), then the tool is taken out again.
    struct { double t; float yaw; int have, pressed, again, tries, done; float at[3], out[3], along[3]; } tap;
    double lampT, movedT;
    unsigned char keys[256];   // tests: "keys 57 20" holds W and Space
    int test;
    float testDx, testDy;
} g_desk = {0};
static int g_deskHelp = 1;
// The left forearm held up like looking at a watch: x, y, z of the hand, yaw, pitch, roll (degrees), in the frame of the view
static float g_armPose[6] = {0.10f, -0.11f, -0.42f, -80, 5, -140};

static int DKey(int vk) { return g_desk.keys[vk & 255] || (g_desk.test ? 0 : Key(vk)); }
static int DPressed(int vk) {
    static unsigned char was[256];
    int d = DKey(vk), r = d && !was[vk & 255];
    was[vk & 255] = (unsigned char)d;
    return r;
}
static int DeskPlaying(void) { return g_desk.on && !g_desk.inMenu && Mp_LevelFingerprint() != 0; }

static WNDPROC g_gameProc;
static HWND g_gameWnd;
static volatile LONG g_hideCursor;
static LRESULT CALLBACK DeskWndProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_SETCURSOR && LOWORD(b) == HTCLIENT) { SetCursor(g_hideCursor ? NULL : LoadCursor(NULL, IDC_ARROW)); return TRUE; }
    return CallWindowProcA(g_gameProc, w, m, a, b);
}
static void DeskCursor(int capture) {
    static int was = -1;
    if (g_desk.test) return;
    HWND w = GetForegroundWindow();
    if (capture && w != g_gameWnd && !g_gameWnd) {
        g_gameWnd = w;
        g_gameProc = (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)DeskWndProc);
    }
    if (capture == was) return;
    InterlockedExchange(&g_hideCursor, capture);
    was = capture;
    RECT r;
    if (capture && GetClientRect(w, &r)) {
        MapWindowPoints(w, NULL, (POINT*)&r, 2);
        ClipCursor(&r);
        SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        PostMessageA(w, WM_SETCURSOR, (WPARAM)w, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    } else {
        ClipCursor(NULL);
        if (g_gameWnd) PostMessageA(g_gameWnd, WM_SETCURSOR, (WPARAM)g_gameWnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
}

// Grabbing: the hand goes out along the line of sight, trying to close all the way, and keeps the first thing it gets.
// Walls and handrails only count when there is nothing else, also not a little to the right or left.
static void DeskSweep(int k, int want) {
    double t = Now();
    if (!want) { g_desk.sweep[k].on = 0; return; }
    if (!g_desk.sweep[k].on) { memset(&g_desk.sweep[k], 0, sizeof(g_desk.sweep[k])); g_desk.sweep[k].on = 1; g_desk.sweep[k].t = t; }
    double s = t - g_desk.sweep[k].t;
    int holds = Hands_Holds(k);
    if (g_desk.sweep[k].locked) { g_desk.sweep[k].close = 1; return; }
    g_desk.sweep[k].d = s < 0.74 ? 0.13f + (float)s * 0.5f : 0.5f + (float)(s - 0.74) * 0.75f;      // from close: pod handles hang right in front of the face
    double most = g_desk.sweep[k].pass ? 0.6 : 1.4;      // to the sides only as far as things right in front of us
    if (holds != 2 && s > most && g_desk.sweep[k].pass < 2) {
        g_desk.sweep[k].side = g_desk.sweep[k].pass++ ? -0.055f : 0.055f;
        g_desk.sweep[k].t = t + 0.1;                    // time to get back
        g_desk.sweep[k].close = 0;
        return;
    }
    if (s < 0) { g_desk.sweep[k].close = 0; g_desk.sweep[k].d = 0.13f; return; }
    if (holds == 2 || s > most) {
        g_desk.sweep[k].locked = 1;
        g_desk.sweep[k].yaw = g_yaw; g_desk.sweep[k].pitch = g_pitch;
        g_desk.sweep[k].near_ = holds == 2 && g_desk.sweep[k].d < 0.6f;
        if (g_desk.sweep[k].near_) g_desk.reach[k] = 0.65f;      // see DeskHand
        else if (holds == 2) g_desk.reach[k] = g_desk.sweep[k].d;
        else if (g_desk.sweep[k].wall > 0) g_desk.reach[k] = g_desk.sweep[k].wall;
        if (holds != 2) g_desk.sweep[k].side = 0;
        g_desk.sweep[k].close = holds == 2;       // for the wall: open, go back there, close
        return;
    }
    if (holds == 1 && !g_desk.sweep[k].wall) g_desk.sweep[k].wall = g_desk.sweep[k].d;
    g_desk.sweep[k].close = fmod(s, 0.16) > 0.07;      // closes every 8 cm
}

// Once per picture, from UpdateInput.
static void DeskUpdate(float dt) {
    int focus = GameFocused() || g_desk.test;
    unsigned long long fp = Mp_LevelFingerprint();
    g_desk.inMenu = fp == MENU_FINGERPRINT || Menu_IsOpen();
    if (!focus) { DeskCursor(0); memset(g_desk.want, 0, 12); g_desk.moving = g_desk.point = g_desk.grab = g_desk.grabLeft = g_desk.fire = g_desk.talk = g_desk.arm = 0; return; }
    if (DPressed(VK_F1)) g_deskHelp = !g_deskHelp;
    if (Mp_IsHost()) { if (DPressed(VK_F2)) Bots_Add(); if (DPressed(VK_F3)) Bots_Remove(); }
    if (DPressed(VK_TAB)) g_desk.freeMouse = !g_desk.freeMouse;
    int look = DeskPlaying() && !g_desk.freeMouse;
    float dx = 0, dy = 0;
    if (look && !g_desk.test) {
        RECT r;
        HWND w = GetForegroundWindow();
        POINT m;
        if (g_desk.look && GetClientRect(w, &r) && GetCursorPos(&m)) {
            MapWindowPoints(w, NULL, (POINT*)&r, 2);
            int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
            dx = (float)(m.x - cx); dy = (float)(m.y - cy);
            if (dx || dy) SetCursorPos(cx, cy);
        }
    }
    DeskCursor(look);
    dx += g_desk.testDx; dy += g_desk.testDy; g_desk.testDx = g_desk.testDy = 0;
    g_desk.look = look;
    if (look || g_desk.test) {
        g_yaw -= dx * 0.0022f;
        g_pitch -= dy * 0.0022f;
        g_pitch = fmaxf(-1.5f, fminf(1.5f, g_pitch));
    }
    if (g_desk.inMenu) { memset(g_desk.want, 0, 12); g_desk.moving = g_desk.point = g_desk.grab = g_desk.grabLeft = g_desk.fire = g_desk.talk = g_desk.arm = 0; g_desk.freeMouse = 0; return; }
    g_desk.want[0] = (float)(DKey('D') - DKey('A'));
    g_desk.want[1] = (float)((DKey(VK_SPACE)) - (DKey(VK_SHIFT) || DKey(VK_LSHIFT)));
    g_desk.want[2] = (float)(DKey('W') - DKey('S'));
    g_desk.moving = g_desk.want[0] || g_desk.want[1] || g_desk.want[2];
    g_desk.fast = DKey(VK_CONTROL) || DKey(VK_LCONTROL);
    int l = DKey(VK_LBUTTON), r = DKey(VK_RBUTTON);
    if (r && l) g_desk.grab = 1;                 // stays closed while the left button is held
    if (!l) g_desk.grab = 0;
    g_desk.point = r && !g_desk.grab;
    g_desk.fire = l && !g_desk.grab;
    int close = g_desk.talk || g_desk.arm;      // the dialogue window and the arm are right in front of us
    if (!g_desk.point) { g_desk.pointT = Now(); g_desk.pointD = 0.3f; g_desk.restT = 0; }
    // something buzzes: the fingertip is on it. It rests there (buttons want to be held), then goes on
    else if (Now() - g_buzzT < 0.2 && g_desk.restT < 3.5) g_desk.restT += dt;
    else if (Now() - g_desk.pointT > 0.25) g_desk.pointD = fminf(close ? 0.6f : 1.05f, g_desk.pointD + dt * (close || g_desk.pointD < 0.5f ? 0.25f : 0.09f));     // quickly through what is near, then slowly: some buttons want to be held
    g_desk.grabLeft = DKey('F') || DKey(VK_MBUTTON);
    g_desk.thrust[0] = DKey('Q'); g_desk.thrust[1] = DKey('E');
    int arm = DKey('B');
    if (arm && !g_desk.arm) { g_desk.armYaw = g_yaw; g_desk.armPitch = g_pitch; }      // it stays there, so that one can look at its buttons
    g_desk.arm = arm;
    int talk = DKey('T') || DKey('Z');
    if (talk && !g_desk.talk) g_desk.talkT = Now();
    if (Now() - g_desk.talkT < TALK_WAIT) { g_desk.talkYaw = g_yaw; g_desk.talkPitch = g_pitch; }
    g_desk.talk = talk;        // the game's dialogue button: the replies appear above the left wrist
    float wheel = (float)InterlockedExchange(&g_desk.wheel, 0);
    if (g_desk.point) { g_desk.pointD = fmaxf(0.3f, fminf(1.1f, g_desk.pointD + wheel * 0.05f)); wheel = 0; }
    for (int k = 0; k < 2; k++) {
        DeskSweep(k, k ? g_desk.grab : g_desk.grabLeft);
        if (g_desk.reach[k] == 0) g_desk.reach[k] = 0.62f;
        g_desk.reach[k] += wheel * 0.05f + (DKey(VK_UP) - DKey(VK_DOWN)) * dt * 0.5f + (DPressed(VK_PRIOR) - DPressed(VK_NEXT)) * 0.04f;
        g_desk.reach[k] = fmaxf(0.15f, fminf(1.1f, g_desk.reach[k]));
    }
    for (int k = 0; k < 4; k++)
        if (DPressed('1' + k)) {
            if (MpStory_Asking() || g_desk.talk) InterlockedExchange(&g_desk.pick, k + 1);
            else InterlockedExchange(&g_desk.tool, k + 1);
        }
    if (DPressed(VK_OEM_3) || DPressed('5')) InterlockedExchange(&g_desk.tool, 100);
    if (DPressed('L')) g_desk.lampT = Now();
    if (DPressed('R')) { g_pitch = 0; g_headPos[0] = g_headPos[2] = 0; g_headPos[1] = 1.65f; }
}

static float V3Len3(const float* a, const float* b) { float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2]; return sqrtf(x * x + y * y + z * z); }
// Where line g_desk.poke of the dialogue window is in the view (measured looking 25 degrees down, straight and up; it keeps itself level)
static void DeskLine(float* x, float* y) {
    float u = fmaxf(-1.5f, fminf(1.5f, g_desk.talkPitch / 0.436f));
    *x = -0.352f + 0.0555f * u - 0.0975f * u * u;
    *y = -0.031f - 0.066f * u - 0.018f * u * u - (0.066f - 0.005f * u) * g_desk.poke;
}
#define TAP_TIME 1.15
static int DeskTapping(void) { return g_desk.tap.t && Now() - g_desk.tap.t < TAP_TIME; }
static void DeskTapStart(void) { g_desk.tap.t = Now(); g_desk.tap.yaw = g_yaw; g_desk.tap.have = g_desk.tap.pressed = 0; }
void Desk_NewPlayer(void) { g_desk.tap.done = g_desk.tap.tries = 0; g_desk.tap.t = 0; }       // the player's own level was loaded anew
static int DeskPoking(void) { return g_desk.talk && Now() - g_desk.pokeT < 1.5; }

// Once per picture, with the player's place in the world: which button is the finger to go to?
static void DeskSnap(const ovrPosef* head, const ovrPosef* rhand, ovrQuatf rq, const float rp[3]) {
    static int was;
    if (DeskTapping()) {                         // where is the button on the right hand?
        float h[3] = {-rhand->Position.x, rhand->Position.y, -rhand->Position.z}, hw[3], at[3], turn[4], v[3];
        RotateVec(rq, h, hw);
        for (int c = 0; c < 3; c++) hw[c] += rp[c];
        int s = Hands_ToolButton(hw, at, turn);
        if (s >= 0) {
            ovrQuatf q = {turn[0], turn[1], turn[2], turn[3]};
            float z[3] = {0, 0, 1}, y[3] = {0, 1, 0}, o[3];
            WorldToOvr(at, rq, rp, g_desk.tap.at);
            RotateVec(q, z, v);
            for (int c = 0; c < 3; c++) v[c] += at[c];
            WorldToOvr(v, rq, rp, o);
            for (int c = 0; c < 3; c++) g_desk.tap.out[c] = o[c] - g_desk.tap.at[c];
            RotateVec(q, y, v);
            for (int c = 0; c < 3; c++) v[c] += at[c];
            WorldToOvr(v, rq, rp, o);
            for (int c = 0; c < 3; c++) g_desk.tap.along[c] = o[c] - g_desk.tap.at[c];
            g_desk.tap.have = 1;
            if (s == 3) g_desk.tap.pressed = 1;
        }
    }
    int poke = DeskPoking(), on = DeskPlaying() && (g_desk.point || poke);
    static double hangs;                         // since when the right hand has been back down
    if (!on) {
        g_desk.snap = 0; was = 0;
        if (!DeskPlaying() || g_desk.grab || g_desk.fire || g_desk.thrust[1]) hangs = Now();
        if (Now() - hangs > 0.4) {
            float h[3] = {-rhand->Position.x, rhand->Position.y, -rhand->Position.z}, hw[3];
            RotateVec(rq, h, hw);
            for (int c = 0; c < 3; c++) hw[c] += rp[c];
            Hands_OwnButtons(hw);
        }
        return;
    }
    hangs = Now();
    ovrQuatf view = head->Orientation;
    if (poke) {                                  // a number key: towards that line of the dialogue window
        float x, y;
        DeskLine(&x, &y);
        view = QuatMul(QuatYawPitch(g_desk.talkYaw, g_desk.talkPitch), QuatYawPitch(atanf(-x), atanf(y / sqrtf(1 + x * x))));
    }
    float ahead[3] = {0, 0, -1}, d[3], e[3] = {head->Position.x, head->Position.y, head->Position.z}, ew[3], dw[3], at[3];
    RotateVec(view, ahead, d);
    float ee[3] = {-e[0], e[1], -e[2]}, de[3] = {-d[0], d[1], -d[2]};
    RotateVec(rq, ee, ew);
    RotateVec(rq, de, dw);
    for (int c = 0; c < 3; c++) ew[c] += rp[c];
    int id = 0;
    if (Hands_NearButton(ew, dw, g_desk.arm ? 0.22f : poke ? 0.12f : 0.07f, at, &id)) {
        if (!g_desk.snap || g_desk.snapId != id) { g_desk.snapD = 0.22f; if (!was) Log("desk: finger to a button %.2f m away", V3Len3(at, ew)); }
        g_desk.snap = 1; g_desk.snapId = id;
        WorldToOvr(at, rq, rp, g_desk.snapAt);
        was = 1;
    } else g_desk.snap = 0;
}

// Where a hand is. In the frame of the head: x right, y up, z back.
static int DeskHand(int hand, ovrPosef* p) {
    static double last[2];
    if (!DeskPlaying() || g_cmd.handSet[hand] || g_cmd.aimSet[hand] || g_cmd.reach[hand]) return 0;
    if (DeskTapping()) {                         // the left finger presses the button on the right hand
        double s = Now() - g_desk.tap.t;
        ovrQuatf view = QuatYawPitch(g_desk.tap.yaw, -0.1745f);
        float want[3] = {0.06f, -0.14f, -0.42f}, o[3];
        if (hand || !g_desk.tap.have) {
            if (!hand) { want[0] = -0.16f; want[1] = -0.12f; }
            RotateVec(view, want, o);
            for (int i = 0; i < 3; i++) o[i] += i == 1 ? g_headPos[1] + HeadHeightOffset() : g_headPos[i];
            p->Orientation = view;
        } else {
            // the fingertip is 8 cm ahead of the hand, 2.5 cm left and 4.2 below; it comes from outside, goes 2 cm deep and back
            float u = s < 0.4 ? 0.06f : s < 0.75 ? 0.06f - (float)(s - 0.4) / 0.35f * 0.08f : s < 0.88 ? -0.02f : -0.02f + (float)(s - 0.88) * 0.5f;
            float tip[3] = {-0.025f, -0.0416f, -0.08f}, t[3];
            float ty = -1.0472f, tt[3];
            RotateVec(QuatYawPitch(ty, 0), tip, tt);
            tt[1] = -0.0416f;
            RotateVec(view, tt, t);
            for (int i = 0; i < 3; i++) o[i] = g_desk.tap.at[i] + g_desk.tap.out[i] * u - 0.02f * g_desk.tap.along[i] - t[i];
            p->Orientation = QuatYawPitch(g_desk.tap.yaw + ty, -0.1745f);
        }
        p->Position.x = o[0]; p->Position.y = o[1]; p->Position.z = o[2];
        g_desk.handInit &= ~(1 << hand);
        return 1;
    }
    float side = hand ? 1.0f : -1.0f, to[3] = {side * 0.22f, -0.42f, -0.28f}, ty = 0, tp = -0.25f, far_ = g_desk.reach[hand];
    int out = hand ? g_desk.point || g_desk.grab : g_desk.grabLeft;
    int aim = (hand && g_desk.fire) || g_desk.thrust[hand];
    int sweep = out && g_desk.sweep[hand].on;
    if (sweep && !g_desk.sweep[hand].locked) far_ = g_desk.sweep[hand].d;
    if (hand && g_desk.point) far_ = 0.3f + floorf((g_desk.pointD - 0.3f) / 0.05f + 0.5f) * 0.05f;      // in small steps: buttons want a finger that rests
    if (out) { to[0] = sweep ? g_desk.sweep[hand].side : hand ? -POINT_LEFT : 0.012f; to[1] = sweep ? 0 : hand ? POINT_UP : 0.07f; to[2] = -far_; tp = 0; }
    else if (hand && g_desk.fire) {
        // Tools (cutter, scanner) shoot 12.6 degrees below and 1.1 right of where the hand points, from 4 cm right, 2 cm above and
        // 4.5 cm in front of it (measured). Aimed so that the beam meets the line of sight at what is under the crosshair. It starts
        // only 5 cm right of the line of sight and 3.5 below: small things (the I/O port, 5 cm) are hit even when the distance is off.
        float away = fmaxf(0.35f, Bots_Sight() - 0.5f);
        to[0] = 0.007f; to[1] = -0.117f; to[2] = -0.455f;
        ty = atanf(0.05f / away) + 0.0192f; tp = atanf(0.035f / away) + 0.22f;     // checked with the scanner's own hit point (scanner + 0x5b8): 0.6 cm
    }
    else if (aim) { to[0] = side * 0.17f; to[1] = -0.18f; to[2] = -0.45f; ty = side * atanf(0.17f / 6); tp = atanf(0.18f / 6); }
    else if (!hand && g_desk.arm) { to[0] = g_armPose[0]; to[1] = g_armPose[1]; to[2] = g_armPose[2]; ty = g_armPose[3] * 0.0174533f; tp = g_armPose[4] * 0.0174533f; }
    else if (!hand && g_desk.talk) { to[0] = -0.17f; to[1] = -0.20f; to[2] = -0.42f; tp = 0; }
    double lamp = Now() - g_desk.lampT;
    if (hand && lamp < 1.1) {                    // a tap on the lamp at the side of the helmet
        to[0] = lamp > 0.35 && lamp < 0.75 ? 0.07f : 0.26f; to[1] = 0.01f; to[2] = 0; ty = 1.5708f; tp = 0;
    }
    double t = Now();
    float dtHand = (float)fmin(t - last[hand], 0.1), k = 1 - expf(-(float)(t - last[hand]) / 0.05f);
    last[hand] = t;
    if (!(g_desk.handInit & 1 << hand)) { k = 1; g_desk.handInit |= 1 << hand; }
    for (int i = 0; i < 3; i++) g_desk.hand[hand][i] += (to[i] - g_desk.hand[hand][i]) * k;
    g_desk.yaw[hand] += (ty - g_desk.yaw[hand]) * k;
    g_desk.pitch[hand] += (tp - g_desk.pitch[hand]) * k;
    int follows = out || aim || lamp < 1.1 || (!hand && (g_desk.talk || g_desk.arm));      // hanging hands do not go up and down with the view
    static float look[2];
    look[hand] += ((follows ? g_pitch : g_pitch * 0.25f) - look[hand]) * k;
    ovrQuatf hq = QuatYawPitch(g_yaw, look[hand]);
    if (!hand && g_desk.arm) hq = QuatYawPitch(g_desk.armYaw, g_desk.armPitch);
    if (hand && DeskPoking()) {
        float s = (float)(t - g_desk.pokeT), x, y;
        DeskLine(&x, &y);
        float at[3] = {-POINT_LEFT, POINT_UP, -(0.3f + 0.05f * floorf(fmaxf(0, s - 0.2f) * 5))};
        hq = QuatYawPitch(g_desk.talkYaw, g_desk.talkPitch);
        g_desk.yaw[1] = atanf(-x); g_desk.pitch[1] = atanf(y * cosf(g_desk.yaw[1]));
        RotateVec(QuatYawPitch(g_desk.yaw[1], g_desk.pitch[1]), at, g_desk.hand[1]);
    }
    if (hand && g_desk.snap && (g_desk.point || DeskPoking())) {
        float v[3] = {g_desk.snapAt[0] - g_headPos[0], g_desk.snapAt[1] - g_headPos[1] - HeadHeightOffset(), g_desk.snapAt[2] - g_headPos[2]};
        float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        g_desk.snapD = fminf(l, g_desk.snapD + dtHand * 1.1f);
        hq = QuatYawPitch(atan2f(-v[0], -v[2]), asinf(v[1] / fmaxf(l, 0.01f)));
        g_desk.hand[1][0] = -POINT_LEFT; g_desk.hand[1][1] = POINT_UP; g_desk.hand[1][2] = -(g_desk.snapD - POINT_AHEAD);
        g_desk.yaw[1] = g_desk.pitch[1] = 0;
    }
    float o[3];
    RotateVec(hq, g_desk.hand[hand], o);
    if (sweep && g_desk.sweep[hand].locked && g_desk.sweep[hand].near_) {
        // grabbed close to the face: the hand starts where it grabbed and moves with the view like a hand at arm's length,
        // else turning the view hardly moves it and handles cannot be pulled
        float back[3] = {0, 0, -g_desk.hand[hand][2] - g_desk.sweep[hand].d}, b[3];
        RotateVec(QuatYawPitch(g_desk.sweep[hand].yaw, g_desk.sweep[hand].pitch), back, b);
        // ... but hardly swings forward on the way down: a handle that is pulled away from its rail slips out of the hand
        float from[3] = {0, 0, -g_desk.sweep[hand].d}, g[3], ahead[3] = {0, 0, -1}, f[3], swing = 0;
        RotateVec(QuatYawPitch(g_desk.sweep[hand].yaw, g_desk.sweep[hand].pitch), from, g);
        RotateVec(QuatYawPitch(g_desk.sweep[hand].yaw, 0), ahead, f);
        for (int i = 0; i < 3; i++) { o[i] += b[i]; swing += (o[i] - g[i]) * f[i]; }
        for (int i = 0; i < 3; i++) o[i] -= 0.75f * swing * f[i];
    }
    p->Position.x = g_headPos[0] + o[0];
    p->Position.y = g_headPos[1] + HeadHeightOffset() + o[1];
    p->Position.z = g_headPos[2] + o[2];
    ovrQuatf a = hq, b = QuatYawPitch(g_desk.yaw[hand], g_desk.pitch[hand]);
    p->Orientation.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    p->Orientation.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    p->Orientation.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    p->Orientation.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    static float roll;
    if (!hand) {
        roll += ((g_desk.arm ? g_armPose[5] * 0.0174533f : 0) - roll) * k;
        float s = sinf(roll / 2), c = cosf(roll / 2);
        ovrQuatf q = p->Orientation;                 // q * (0, 0, s, c)
        p->Orientation.x = q.x * c + q.y * s; p->Orientation.y = q.y * c - q.x * s;
        p->Orientation.z = q.z * c + q.w * s; p->Orientation.w = q.w * c - q.z * s;
    }
    return 1;
}

static void DeskButtons(ovrInputState* in) {
    if (!(GameFocused() || g_desk.test)) return;
    if (DKey(VK_ESCAPE) || DKey('M')) in->Buttons |= ovrButton_Enter;
    if (g_desk.inMenu) return;
    if (g_desk.thrust[0]) in->Buttons |= ovrButton_Y;
    if (g_desk.thrust[1]) in->Buttons |= ovrButton_B;
    if (g_desk.talk && Now() - g_desk.talkT >= TALK_WAIT) in->Buttons |= ovrButton_X;
    if (DKey('X')) in->Buttons |= ovrButton_A;
    if (DKey('C')) in->Buttons |= ovrButton_LThumb;       // boost
    if (DKey('V')) in->Buttons |= ovrButton_RThumb;       // brake
    in->Thumbstick[1].x = (float)(DKey(VK_RIGHT) - DKey(VK_LEFT));
    if (g_desk.fire) in->IndexTrigger[1] = 1;
    if (DKey('G')) in->IndexTrigger[0] = 1;
    if (g_desk.grab && g_desk.sweep[1].close) in->HandTrigger[1] = in->IndexTrigger[1] = 1;
    if (g_desk.grabLeft && g_desk.sweep[0].close) in->HandTrigger[0] = in->IndexTrigger[0] = 1;
    double lamp = Now() - g_desk.lampT;
    if (g_desk.point || lamp < 1.1 || DeskPoking()) {
        in->HandTrigger[1] = 1;
        in->Touches |= ovrTouch_RIndexPointing;
    }
}

// Game thread, every frame.
void Desk_GameTick(unsigned char* nav, unsigned char* tools) {
    static double last;
    double t = Now();
    float dt = (float)fmin(t - last, 0.1);
    last = t;
    if (!g_desk.on || g_desk.inMenu) return;
    LONG pick = InterlockedExchange(&g_desk.pick, 0);
    if (pick && !MpStory_PickLine(pick - 1) && g_desk.talk) { g_desk.poke = pick - 1; g_desk.pokeT = t; }
    unsigned char* exe = (unsigned char*)GetModuleHandleA(NULL);
    LONG tool = InterlockedExchange(&g_desk.tool, 0);
    __try {
        if (tool && tools) {
            if (tool == 100) ((void(__fastcall*)(void*, unsigned, int, UINT64))(exe + 0x59bfd0))(tools, 0, 0, *(UINT64*)(exe + 0x1444f38));
            else {
                int r = ((int(__fastcall*)(void*, unsigned, UINT64))(exe + 0x59bee0))(tools, 0, (UINT64)(tool - 1));
                Log("desk: tool %ld: %s", tool, r ? "on" : "not there yet");
                if (r && tool == 3 && !g_desk.tap.done && !g_desk.tap.again) { g_desk.tap.again = 1; DeskTapStart(); }
            }
        }
        if (g_desk.tap.again && !DeskTapping()) {
            g_desk.tap.again = 0;
            if (g_desk.tap.pressed) {
                g_desk.tap.done = 1;
                int r = tools ? ((int(__fastcall*)(void*, unsigned, UINT64))(exe + 0x59bee0))(tools, 0, 2) : 0;
                Log("desk: the button on the hand was pressed, scanner %s", r ? "on again" : "not there");
            } else {
                Log("desk: the button on the hand was missed");
                if (++g_desk.tap.tries < 3) { g_desk.tap.again = 1; DeskTapStart(); }
            }
        }
        if (g_desk.moving || g_desk.point || g_desk.talk || g_desk.arm || DeskTapping()) g_desk.movedT = t;      // holds still while pressing things
        if (!nav || t - g_desk.movedT > 1.5) return;
        unsigned char* i = *(unsigned char**)(nav + 0xe8) + *(unsigned short*)(*(unsigned char**)(nav + 0xb8)) * 0x988;
        if (i[0x8f4] && (*(unsigned*)(i + 0x314) & 1) == 0) return;          // the game holds the player
        float dir[3] = {g_desk.want[0], 0, -g_desk.want[2]}, w[3], len;
        RotateVec(QuatYawPitch(g_yaw, g_pitch), dir, w);
        w[1] += g_desk.want[1];
        len = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        float sp = g_desk.fast ? DESK_FAST : DESK_SPEED, e[3] = {-w[0], w[1], -w[2]}, to[3];
        ovrQuatf q = {((float*)(i + 0x410))[0], ((float*)(i + 0x410))[1], ((float*)(i + 0x410))[2], ((float*)(i + 0x410))[3]};
        RotateVec(q, e, to);
        float v[4] = {0}, d[3], dl = 0, most = (g_desk.moving ? 9.0f : 6.0f) * dt;
        memcpy(v, i + 0x500, 12);
        for (int c = 0; c < 3; c++) { to[c] = len > 0.01f ? to[c] / len * sp : 0; d[c] = to[c] - v[c]; dl += d[c] * d[c]; }
        dl = sqrtf(dl);
        for (int c = 0; c < 3; c++) v[c] += dl > most ? d[c] * most / dl : d[c];
        ((void(__fastcall*)(void*, unsigned, const float*))(exe + 0x518320))(nav, 0, v);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// The list of keys, next to the picture (F1).
static const char kDeskHelp[] =
    "CONTROLS  (F1 hides this)\n\n"
    "Mouse\tlook around\nW A S D\tfly\nSpace / Shift\tup / down\nCtrl\tfaster\n\n"
    "Right mouse\tpoint: hold it on a button\nRight + left\tgrab and hold\nLeft mouse\tuse the tool (hold)\n"
    "F / middle\tgrab with the left hand\nMouse wheel\thand further / closer\n\n"
    "T (hold)\tdialogue button: shows the replies\n1 2 3 4\tpick a reply; otherwise: tools\n2 / 3\tcutter / scanner\n5\tput the tool away\nB (hold)\tlook at the computer on your arm\nL\thelmet lamp\n"
    "Q / E\tleft / right thruster\nC / V\tboost / brake\nArrows l/r\tturn\n\n"
    "Esc or M\tmenu\nTab\tfree the mouse\nR\tlook straight\nF2 / F3\tadd / remove a bot (host)\nF9\tmute your voice";
static const char kDeskAsk[] = "Waiting for your reply: hold T to see the answers,\nthen press 1 - 4 (or poke it: right mouse)";
static int g_deskAsking;
#define DESK_HELP_H 622
#define DESK_ASK_H 58
static LRESULT CALLBACK DeskHelpProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT r;
        GetClientRect(w, &r);
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
        HFONT f = CreateFontA(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI"), o = (HFONT)SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(235, 240, 245));
        InflateRect(&r, -14, -10);
        DRAWTEXTPARAMS tp = {sizeof(tp), 18, 0, 0, 0};
        if (g_deskAsking) {
            SetTextColor(dc, RGB(255, 190, 60));
            DrawTextA(dc, kDeskAsk, -1, &r, DT_NOPREFIX);
            SetTextColor(dc, RGB(235, 240, 245));
            r.top += DESK_ASK_H;
        }
        if (g_deskHelp) DrawTextExA(dc, (char*)kDeskHelp, -1, &r, DT_EXPANDTABS | DT_TABSTOP | DT_NOPREFIX, &tp);
        SelectObject(dc, o);
        DeleteObject(f);
        EndPaint(w, &ps);
        return 0;
    }
    return DefWindowProcA(w, m, a, b);
}
static BOOL CALLBACK DeskFindWindow(HWND w, LPARAM out) {
    DWORD pid;
    RECT r;
    char cls[64] = "";
    GetWindowThreadProcessId(w, &pid);
    GetClassNameA(w, cls, sizeof(cls));
    if (pid != GetCurrentProcessId() || !IsWindowVisible(w) || !strcmp(cls, "LoneEchoKeys") || !GetClientRect(w, &r) || r.right < 300) return TRUE;
    *(HWND*)out = w;
    return FALSE;
}
static LRESULT CALLBACK DeskWheel(int code, WPARAM a, LPARAM b) {
    if (code == HC_ACTION && a == WM_MOUSEWHEEL && DeskPlaying() && GameFocused()) InterlockedExchangeAdd(&g_desk.wheel, (short)HIWORD(((MSLLHOOKSTRUCT*)b)->mouseData) > 0 ? 1 : -1);
    return CallNextHookEx(NULL, code, a, b);
}
static DWORD WINAPI DeskHelpThread(LPVOID a) {
    (void)a;
    SetWindowsHookExA(WH_MOUSE_LL, DeskWheel, g_self, 0);
    WNDCLASSA c = {0};
    c.lpfnWndProc = DeskHelpProc; c.hInstance = g_self; c.lpszClassName = "LoneEchoKeys";
    RegisterClassA(&c);
    HWND game = NULL, w = CreateWindowExA(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, "LoneEchoKeys", "", WS_POPUP, 0, 0, 400, DESK_HELP_H, NULL, NULL, g_self, NULL);
    if (!w) return 0;
    SetLayeredWindowAttributes(w, 0, 190, LWA_ALPHA);
    int shown = 0, wasH = 0;
    for (;;) {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
        if (!game || !IsWindow(game)) { game = NULL; EnumWindows(DeskFindWindow, (LPARAM)&game); }
        int asking = MpStory_Asking(), h = (g_deskHelp ? DESK_HELP_H : 0) + (asking ? DESK_ASK_H : 0);
        int want = game && h && (GameFocused() || g_desk.test) && !IsIconic(game);
        if (want) {
            POINT p = {12, 12};
            ClientToScreen(game, &p);
            SetWindowPos(w, HWND_TOPMOST, p.x, p.y, 400, h, SWP_NOACTIVATE | (shown ? 0 : SWP_SHOWWINDOW));
            if (h != wasH) { g_deskAsking = asking; wasH = h; InvalidateRect(w, NULL, FALSE); }
        } else if (shown) ShowWindow(w, SW_HIDE);
        shown = want;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
    }
}
