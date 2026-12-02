// NWNPad - the game's message / confirmation pop-ups (CPanelOk, CPanelOkCancel, CPanelOkScroll,
// CPanelYesNoCancel) shown as gamepad dialogs: the texts the panel sets on activation are captured,
// the buttons are pressed through the panel's own handlers.
#include "popup.h"
#include "guiscan.h"
#include "navcursor.h"
#include "ui.h"
#include "uikit.h"
#include "render.h"
#include "game.h"
#include "hooks.h"
#include "text.h"
#include "pad.h"
#include "log.h"
#include <windows.h>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <cstring>
#include <cmath>

using namespace G;
using namespace R;

extern void (*g_textSink)(void* gob, const char* s, bool reset);

namespace {
typedef void (*PanelFn)(void*);
PanelFn o_Activate = nullptr;
PanelFn fHide = nullptr;

enum Kind { K_NONE, K_OK, K_OKCANCEL, K_OKSCROLL, K_YESNOCANCEL };
struct BtnRect { float x, y, w, h; int action; };
struct Pop {
    void* panel = nullptr;
    Kind kind = K_NONE;
    std::string message;
    std::vector<std::string> buttons;    // in on-screen order
    double time = 0;
    bool ready = false;
};
Pop g_pop;
void* g_pending = nullptr;               // activated this frame, texts still arriving
std::map<void*, std::string> g_texts;
double g_shownAt = 0;
PanelFn fOk = nullptr, fOkCancelOk = nullptr, fOkCancelCancel = nullptr, fScrollOk = nullptr, fYes = nullptr, fNo = nullptr, fCancel = nullptr;

// mouse & keyboard state for the active popup
std::vector<BtnRect> g_btnRects;
int g_hoverBtn = -1;
int g_pressedBtn = -1;
int g_lastGx = -1, g_lastGy = -1;
bool g_prevMouseDown = false;
bool g_prevEnter = false, g_prevSpace = false, g_prevEsc = false, g_prevY = false, g_prevN = false;

bool WindowFocused() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
bool KeyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

void ResetInputState() {
    g_btnRects.clear();
    g_hoverBtn = -1;
    g_pressedBtn = -1;
    g_lastGx = g_lastGy = -1;
    g_prevMouseDown = KeyDown(VK_LBUTTON);
    g_prevEnter = KeyDown(VK_RETURN);
    g_prevSpace = KeyDown(VK_SPACE);
    g_prevEsc = KeyDown(VK_ESCAPE);
    g_prevY = KeyDown('Y');
    g_prevN = KeyDown('N');
}

void Sink(void* gob, const char* s, bool reset) {
    std::string& t = g_texts[gob];
    if (reset) t.clear();
    t += G2UClean(s);
}

Kind KindOf(void* p) {
    const char* n = ClassName(p);
    if (!strcmp(n, "CPanelOk")) return K_OK;
    if (!strcmp(n, "CPanelOkCancel")) return K_OKCANCEL;
    if (!strcmp(n, "CPanelOkScroll")) return K_OKSCROLL;
    if (!strcmp(n, "CPanelYesNoCancel")) return K_YESNOCANCEL;
    return K_NONE;
}

void hk_Activate(void* panel) {
    o_Activate(panel);
    if (KindOf(panel) == K_NONE) return;
    g_pending = panel;
    g_texts.clear();
    g_textSink = Sink;
    if (UI_PadPresent()) Gui_HidePanel(panel);
}

void* GuiMan() {
    static void** p = (void**)GetProcAddress(GetModuleHandleA(nullptr), "?g_pGuiMan@@3PEAVCGuiMan@@EA");
    return p ? *p : nullptr;
}
bool MousePos(float& mx, float& my, int& gx, int& gy) {
    void* gm = GuiMan();
    if (!gm) return false;
    int gw = F<int>(gm, 0xb8), gh = F<int>(gm, 0xbc);
    if (gw <= 0 || gh <= 0) return false;
    gx = F<int>(gm, 0xd4); gy = F<int>(gm, 0xd8);
    mx = gx * (float)W() / (float)gw;
    my = (float)H() - gy * (float)H() / (float)gh;
    return true;
}
bool IsModal(void* panel) {
    void* gm = GuiMan();
    if (!gm) return false;
    int n = F<int>(gm, 0x90);
    void** arr = F<void**>(gm, 0x88);
    for (int i = 0; arr && i < n && i < 64; i++) if (arr[i] == panel) return true;
    return false;
}
bool IsTop(void* panel) {
    void* gm = GuiMan();
    if (!gm) return false;
    int n = F<int>(gm, 0x90);
    void** arr = F<void**>(gm, 0x88);
    return n > 0 && arr && arr[n - 1] == panel;
}

// texts set by the panel: find which of its own fields point at each text object
void Finish() {
    void* p = g_pending;
    g_pending = nullptr;
    g_textSink = nullptr;
    if (!p || !IsModal(p)) return;
    struct T { size_t off; std::string s; };
    std::vector<T> found;
    for (auto& kv : g_texts) {
        if (kv.second.empty()) continue;
        for (size_t off = 8; off < 0x600; off += 8) {
            if (!Readable((char*)p + off, 8)) break;
            if (F<void*>(p, off) == kv.first) { found.push_back({off, kv.second}); break; }
        }
    }
    g_texts.clear();
    if (found.empty()) { Log("popup: %s - no texts found", ClassName(p)); return; }
    std::sort(found.begin(), found.end(), [](const T& a, const T& b) { return a.off < b.off; });
    // the message is the longest text; the others are the button labels in field order
    size_t mi = 0;
    for (size_t i = 1; i < found.size(); i++) if (found[i].s.size() > found[mi].s.size()) mi = i;
    Pop q;
    q.panel = p; q.kind = KindOf(p); q.message = found[mi].s; q.time = g_pad.now; q.ready = true;
    for (size_t i = 0; i < found.size(); i++) if (i != mi) q.buttons.push_back(found[i].s);
    g_pop = q;
    g_shownAt = g_pad.now;
    ResetInputState();
    Log("popup: %s '%.60s' (%d buttons)", ClassName(p), q.message.c_str(), (int)q.buttons.size());
}

void Press(int which) {     // 0 = confirm (A), 1 = second (X: "No"), 2 = cancel (B)
    void* p = g_pop.panel;
    g_pop = Pop();
    g_btnRects.clear();
    g_hoverBtn = g_pressedBtn = -1;
    if (!p || !IsModal(p)) return;
    Log("popup: press %d", which);
    switch (KindOf(p)) {
    case K_OK: if (fOk) fOk(p); break;
    case K_OKSCROLL: if (fScrollOk) fScrollOk(p); break;
    case K_OKCANCEL: if (which == 0 && fOkCancelOk) fOkCancelOk(p); else if (fOkCancelCancel) fOkCancelCancel(p); break;
    case K_YESNOCANCEL:
        if (which == 0 && fYes) fYes(p);
        else if (which == 1 && fNo) fNo(p);
        else if (fCancel) fCancel(p);
        break;
    default: break;
    }
}
}  // namespace

void Popup_InstallHooks() {
    HMODULE exe = GetModuleHandleA(nullptr);
    auto P = [&](const char* n) { return (PanelFn)GetProcAddress(exe, n); };
    fHide = P("?Hide@CGuiPanel@@QEAAXXZ");
    fOk = P("?OnOkButtonPressed@CPanelOk@@MEAAXXZ");
    fOkCancelOk = P("?OnOkButtonPressed@CPanelOkCancel@@IEAAXXZ");
    fOkCancelCancel = P("?OnCancelButtonPressed@CPanelOkCancel@@IEAAXXZ");
    fScrollOk = P("?OnOkButtonPressed@CPanelOkScroll@@IEAAXXZ");
    fYes = P("?HandleYesButton@CPanelYesNoCancel@@IEAAXXZ");
    fNo = P("?HandleNoButton@CPanelYesNoCancel@@IEAAXXZ");
    fCancel = P("?HandleCancelButton@CPanelYesNoCancel@@IEAAXXZ");
    void* a = (void*)GetProcAddress(exe, "?Activate@CGuiModalPanel@@QEAAXXZ");
    if (a) o_Activate = (PanelFn)Hook_Create((uintptr_t)a - G::base + 0x140000000ULL, (void*)hk_Activate, "CGuiModalPanel::Activate");
}

void Popup_Frame() {
    if (g_pending) Finish();
    if (!UI_PadPresent() && g_pop.panel && IsModal(g_pop.panel)) {        // mouse user: give the panel back
        Gui_ShowPanel(g_pop.panel);
        g_pop = Pop();
        g_btnRects.clear();
        g_hoverBtn = g_pressedBtn = -1;
    }
    if (g_pop.panel && !IsModal(g_pop.panel)) { g_pop = Pop(); g_btnRects.clear(); g_hoverBtn = g_pressedBtn = -1; }
}

bool Popup_Active() { return g_pop.panel != nullptr && IsTop(g_pop.panel); }
void* Popup_Panel() { return Popup_Active() ? g_pop.panel : nullptr; }
bool Popup_Handled(void* panel) { return panel && panel == g_pop.panel; }
bool Popup_KeepHidden(void* p) { return p && UI_PadPresent() && (p == g_pop.panel || p == g_pending); }

bool Popup_Input() {
    if (!Popup_Active()) return false;
    if (fHide && (F<uint32_t>(g_pop.panel, 0xb0) & 2) == 0) fHide(g_pop.panel);

    bool focused = WindowFocused();
    float mx = 0, my = 0; int gx = 0, gy = 0;
    bool hasMouse = MousePos(mx, my, gx, gy);
    if (hasMouse) {
        if (g_lastGx >= 0 && (abs(gx - g_lastGx) > 2 || abs(gy - g_lastGy) > 2)) Cursor_SetMouseVisible(true);
        g_lastGx = gx; g_lastGy = gy;
    }
    g_hoverBtn = -1;
    if (hasMouse && focused) {
        for (int i = 0; i < (int)g_btnRects.size(); i++) {
            const auto& r = g_btnRects[i];
            if (mx >= r.x && mx <= r.x + r.w && my >= r.y && my <= r.y + r.h) { g_hoverBtn = i; break; }
        }
    }

    bool mouseDown = focused && KeyDown(VK_LBUTTON);
    bool enterDown = focused && KeyDown(VK_RETURN);
    bool spaceDown = focused && KeyDown(VK_SPACE);
    bool escDown = focused && KeyDown(VK_ESCAPE);
    bool yDown = focused && KeyDown('Y');
    bool nDown = focused && KeyDown('N');

    bool ready = g_pad.now - g_shownAt >= 0.25;               // ignore the press that opened it
    int act = -1;
    if (ready) {
        if (g_pad.Pressed(PB_A)) act = 0;
        else if (g_pad.Pressed(PB_X) && g_pop.kind == K_YESNOCANCEL) act = 1;
        else if (g_pad.Pressed(PB_B) && g_pop.kind != K_OK && g_pop.kind != K_OKSCROLL) act = 2;
        else if (g_pad.Pressed(PB_B)) act = 0;
        else if (mouseDown && !g_prevMouseDown) g_pressedBtn = g_hoverBtn;
        else if (!mouseDown && g_prevMouseDown) {
            if (g_pressedBtn >= 0 && g_pressedBtn == g_hoverBtn && g_pressedBtn < (int)g_btnRects.size())
                act = g_btnRects[g_pressedBtn].action;
            g_pressedBtn = -1;
        } else if ((enterDown && !g_prevEnter) || (spaceDown && !g_prevSpace)) act = 0;
        else if (escDown && !g_prevEsc) act = (g_pop.kind != K_OK && g_pop.kind != K_OKSCROLL) ? 2 : 0;
        else if (yDown && !g_prevY && g_pop.kind == K_YESNOCANCEL) act = 0;
        else if (nDown && !g_prevN && g_pop.kind == K_YESNOCANCEL) act = 1;
    } else if (!mouseDown) {
        g_pressedBtn = -1;
    }

    g_prevMouseDown = mouseDown;
    g_prevEnter = enterDown;
    g_prevSpace = spaceDown;
    g_prevEsc = escDown;
    g_prevY = yDown;
    g_prevN = nDown;

    if (act >= 0) Press(act);
    return true;
}

void Popup_Draw() {
    if (!Popup_Active()) return;
    float t = (float)fmin(1.0, (g_pad.now - g_shownAt) / 0.14);
    float a = 1 - (1 - t) * (1 - t);
    R::Rect(0, 0, (float)W(), (float)H(), Col(0, 0, 0, (int)(120 * a)));
    float w = fminf(px(720), W() - px(80));
    float tw = w - px(80);
    float th = TextWrap(FONT_BODY, px(23), 0, 0, tw, g_pop.message.c_str(), Theme::Text, 1, 1.3f, true);
    th = fminf(th, H() * 0.55f);
    float h = px(60) + th + px(110);
    float x = (W() - w) * 0.5f, y = (H() - h) * 0.5f - px(20);
    UIK::Panel(x, y, w, h, px(18), a);
    PushClip(x + px(30), y + px(40), w - px(60), th + px(4));
    TextWrap(FONT_BODY, px(23), x + px(40), y + px(44), tw, g_pop.message.c_str(), Theme::Text.alpha(a), 1, 1.3f);
    PopClip();
    // buttons
    struct Btn { PadGlyph glyph; std::string label; int action; };
    std::vector<Btn> b;
    auto lab = [&](size_t i, const char* def) { return i < g_pop.buttons.size() && !g_pop.buttons[i].empty() ? g_pop.buttons[i] : std::string(def); };
    switch (g_pop.kind) {
    case K_OK: case K_OKSCROLL: b.push_back({GL_A, lab(0, "OK"), 0}); break;
    case K_OKCANCEL: b.push_back({GL_A, lab(0, "OK"), 0}); b.push_back({GL_B, lab(1, "Cancel"), 2}); break;
    case K_YESNOCANCEL: b.push_back({GL_A, lab(0, "Yes"), 0}); b.push_back({GL_X, lab(1, "No"), 1}); b.push_back({GL_B, lab(2, "Cancel"), 2}); break;
    default: break;
    }
    float total = 0;
    for (auto& e : b) total += UIK::HintWidth(e.glyph, e.label.c_str(), px(30)) + px(40);
    float bx = x + (w - total + px(40)) * 0.5f, by = y + h - px(62);
    RoundRect(x + px(30), by - px(18), w - px(60), px(1), 0, Theme::Line.alpha(0.4f * a));
    g_btnRects.clear();
    for (int i = 0; i < (int)b.size(); i++) {
        auto& e = b[i];
        float hw = UIK::HintWidth(e.glyph, e.label.c_str(), px(30));
        BtnRect r = {bx - px(14), by - px(8), hw + px(28), px(46), e.action};
        g_btnRects.push_back(r);
        if (i == g_hoverBtn) {
            bool down = (i == g_pressedBtn);
            RoundRect(r.x, r.y, r.w, r.h, px(10), Theme::Gold.alpha((down ? 0.28f : 0.16f) * a));
            RoundRectBorder(r.x, r.y, r.w, r.h, px(10), px(1.5f), Theme::Gold.alpha(0.65f * a));
        }
        bx += UIK::Hint(e.glyph, e.label.c_str(), bx, by, px(30), a) + px(40);
    }
}
