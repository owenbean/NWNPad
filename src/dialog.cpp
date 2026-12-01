// NWNPad - gamepad conversation window (replaces the game's dialogue panel)
#include "dialog.h"
#include "guiscan.h"
#include "uikit.h"
#include "game.h"
#include "gamedata.h"
#include "hooks.h"
#include "pad.h"
#include "config.h"
#include "text.h"
#include "log.h"
#include "ui.h"
#include "talklog.h"
#include <windows.h>
#include <vector>
#include <string>
#include <cmath>

using namespace G;
using namespace R;

namespace {
const uintptr_t VA_ShowDialogEntry = 0x1406fb560;
const uintptr_t VA_ShowDialogReplies = 0x1406fb8e0;
const uintptr_t VA_HandleDialogSelection = 0x1406f81e0;

void (*o_ShowDialogEntry)(void* gig, void* text, uint32_t p3, uint32_t speaker) = nullptr;
void (*o_ShowDialogReplies)(void* gig, int n, void* strs, uint32_t* ids, int p4, uint32_t p5, int p6) = nullptr;
typedef void (*PanelFn)(void*);
PanelFn fHide = nullptr;

struct State {
    bool active = false;
    uint32_t speaker = 0;
    std::string name, text;
    std::vector<std::string> replies;
    int sel = 0;
    int scroll = 0;
    double openTime = 0, textTime = 0;
    bool hasReplies = false;
    bool logOpen = false;
    bool logSnapBottom = false;
    float logScroll = 0;
} DS;

void* GIG() { void* in = Internal(); return in ? F<void*>(in, OFS::In_GuiInGame) : nullptr; }
void* DlgPanel() { void* g = GIG(); return g ? F<void*>(g, 0x70) : nullptr; }

void HidePanel() {
    if (!g_cfg.newDialog || !UI_PadPresent()) return;
    void* p = DlgPanel();
    if (p && fHide && (F<uint32_t>(p, 0xb0) & 2) == 0) fHide(p);
}


void hk_ShowDialogEntry(void* gig, void* text, uint32_t p3, uint32_t speaker) {
    DS.text = ExoStr(text);
    DS.speaker = speaker;
    DS.name = GD::ObjName(speaker);
    DS.replies.clear();
    DS.hasReplies = false;
    DS.sel = 0; DS.scroll = 0;
    if (!DS.active) { DS.openTime = g_pad.now; DS.logOpen = false; DS.logScroll = 0; }
    DS.textTime = g_pad.now;
    DS.active = true;
    Log("dialog entry from %08x '%s'", speaker, DS.name.c_str());
    TalkLog_Npc(DS.speaker, DS.name, DS.text);
    o_ShowDialogEntry(gig, text, p3, speaker);
    HidePanel();
}

void hk_ShowDialogReplies(void* gig, int n, void* strs, uint32_t* ids, int p4, uint32_t p5, int p6) {
    DS.replies.clear();
    for (int i = 0; i < n && i < 64; i++) DS.replies.push_back(ExoStr((char*)strs + i * 16));
    DS.hasReplies = true;
    DS.sel = 0; DS.scroll = 0;
    Log("dialog replies %d (p4=%d p5=%u p6=%d)", n, p4, p5, p6);
    TalkLog_Replies(DS.replies);
    o_ShowDialogReplies(gig, n, strs, ids, p4, p5, p6);
    HidePanel();
}

// every way of answering (pad, mouse, number keys) ends up here
void (*o_HandleDialogSelection)(void* gig, int idx) = nullptr;
void hk_HandleDialogSelection(void* gig, int idx) {
    TalkLog_Choice(idx);
    o_HandleDialogSelection(gig, idx);
}

void Select(int idx) {
    void* g = GIG();
    if (!g || !DlgPanel()) return;
    Log("dialog select %d", idx);
    typedef void (*fn)(void*, int);
    ((fn)A(VA_HandleDialogSelection))(g, idx);
}

void DrawLogOverlay(float a) {
    R::Rect(0, 0, (float)W(), (float)H(), Col(0, 0, 0, (int)(145 * a)));
    float w = fminf(px(1200), W() - px(80));
    float h = fminf(px(760), H() - px(160));
    float x = (W() - w) * 0.5f;
    float y = (H() - h) * 0.5f - px(24);
    float pad = px(28);
    UIK::Panel(x, y, w, h, px(18), a);

    // cached layout for the current conversation, refreshed only when the log or dimensions change
    struct Entry { std::string speaker, text; float h; bool player, showSpeaker; };
    static Talk cachedTalk;
    static std::vector<Entry> entries;
    static float total = 0, lastW = -1, lastFs = -1;
    static uint32_t lastVer = 0;
    const float fs = px(22), fsWho = px(18), sp = 1.24f;
    const float indent = px(34);
    float bodyX = x + pad, bodyY = y + pad + px(54);
    float bodyW = w - pad * 2, bodyH = h - (bodyY - y) - pad;
    uint32_t ver = TalkLog_Version();
    if (ver != lastVer || bodyW != lastW || fs != lastFs) {
        lastVer = ver; lastW = bodyW; lastFs = fs;
        entries.clear(); total = 0;
        cachedTalk = Talk();
        if (TalkLog_Current(cachedTalk)) {
            std::string prevSpeaker;
            for (const auto& l : cachedTalk.lines) {
                Entry e;
                e.player = l.player;
                e.speaker = l.player ? std::string() : (l.who.empty() ? cachedTalk.npc : l.who);
                e.showSpeaker = !e.player && !e.speaker.empty() && e.speaker != prevSpeaker;
                prevSpeaker = e.player ? std::string() : e.speaker;
                e.text = l.text;
                float lw = bodyW - px(22) - (e.player ? indent : px(4));
                e.h = TextWrap(FONT_BODY, fs, 0, 0, lw, e.text.c_str(), Theme::Text, 0, sp, true);
                if (e.showSpeaker) total += px(26);
                total += e.h + px(12);
                entries.push_back(std::move(e));
            }
        }
    }

    std::string title = cachedTalk.npc.empty() ? "Conversation Log" : cachedTalk.npc + "  ·  Conversation Log";
    TextFit(FONT_TITLE, px(28), x + pad, y + pad - px(4), bodyW - px(140), title.c_str(), Theme::Gold.alpha(a));
    if (!entries.empty()) {
        char cnt[32]; snprintf(cnt, sizeof cnt, "%d %s", (int)entries.size(), entries.size() == 1 ? "line" : "lines");
        TextRight(FONT_BODY, px(18), x + w - pad, y + pad + px(4), cnt, Theme::TextDim.alpha(a));
    }
    RoundRect(x + pad, y + pad + px(40), bodyW, px(1), 0, Theme::Line.alpha(0.6f * a));

    float maxS = fmaxf(0.0f, total - bodyH + px(8));
    if (DS.logSnapBottom) { DS.logScroll = maxS; DS.logSnapBottom = false; }
    DS.logScroll = fminf(fmaxf(DS.logScroll, 0.0f), maxS);

    PushClip(bodyX - px(4), bodyY, bodyW + px(8), bodyH);
    if (entries.empty()) {
        TextCentered(FONT_BODY, px(22), x + w * 0.5f, bodyY + bodyH * 0.45f, "Nothing spoken yet", Theme::TextFaint.alpha(a));
    } else {
        float cy = bodyY - DS.logScroll;
        for (const auto& e : entries) {
            float blockH = (e.showSpeaker ? px(26) : 0) + e.h + px(12);
            if (cy + blockH > bodyY - px(40) && cy < bodyY + bodyH + px(40)) {
                if (e.showSpeaker) Text(FONT_TITLE, fsWho, bodyX + px(4), cy, e.speaker.c_str(), Theme::GoldDim.alpha(a));
                float ty = cy + (e.showSpeaker ? px(26) : 0);
                float lx = bodyX + (e.player ? indent : px(4));
                float lw = bodyW - px(22) - (e.player ? indent : px(4));
                if (e.player) RoundRect(lx - px(12), ty + px(4), px(3), fmaxf(px(14), e.h - px(6)), px(1), Col(150, 185, 225, (int)(200 * a)));
                TextWrap(FONT_BODY, fs, lx, ty, lw, e.text.c_str(), (e.player ? Col(176, 200, 228) : Theme::Text).alpha(0.95f * a), 0, sp);
            }
            cy += blockH;
        }
    }
    PopClip();
    if (maxS > 0) {
        float thumb = fmaxf(px(28), bodyH * bodyH / total);
        RoundRect(bodyX + bodyW - px(6), bodyY + (bodyH - thumb) * (DS.logScroll / maxS), px(4), thumb, px(2), Theme::GoldDim.alpha(a));
    }

    HintItem hints[] = {{GL_DPAD, "Scroll"}, {GL_LB, "Page"}, {GL_X, "Close"}, {GL_B, "Back"}};
    UI_DrawHints(hints, 4, a);
}
}  // namespace

void Dialog_InstallHooks() {
    o_ShowDialogEntry = (decltype(o_ShowDialogEntry))Hook_Create(VA_ShowDialogEntry, (void*)hk_ShowDialogEntry, "ShowDialogEntry");
    o_ShowDialogReplies = (decltype(o_ShowDialogReplies))Hook_Create(VA_ShowDialogReplies, (void*)hk_ShowDialogReplies, "ShowDialogReplies");
    o_HandleDialogSelection = (decltype(o_HandleDialogSelection))Hook_Create(VA_HandleDialogSelection, (void*)hk_HandleDialogSelection, "HandleDialogSelection");
    TalkLog_InstallHooks();
    fHide = (PanelFn)GetProcAddress(GetModuleHandleA(nullptr), "?Hide@CGuiPanel@@QEAAXXZ");
}

// the classic conversation panel never reaches the screen while the pad window is up
bool Dialog_KeepHidden(void* p) { return p && p == DlgPanel() && g_cfg.newDialog && UI_PadPresent(); }


bool Dialog_Active() {
    if (!g_cfg.newDialog) return false;
    static double goneSince = -1;
    if (DlgPanel()) goneSince = -1;
    if (DS.active && !DlgPanel()) {
        // the game may drop and recreate the panel between lines: only close after a short absence
        if (goneSince < 0) goneSince = g_pad.now;
        if (g_pad.now - goneSince > 0.3) { DS.active = false; DS.logOpen = false; goneSince = -1; Log("dialog closed"); }
    }
    if (DS.active && !UI_PadPresent()) {
        // pad gone: give the conversation back to the game's own panel
        void* p = DlgPanel();
        Gui_ShowPanel(p);
        DS.logOpen = false;
        return false;
    }
    return DS.active;
}
void* Dialog_Panel() { return DlgPanel(); }

static int ReplyCount() { return DS.hasReplies ? (int)DS.replies.size() : 0; }

bool Dialog_Input() {
    if (!Dialog_Active()) return false;
    HidePanel();
    if (DS.logOpen) {
        if (g_pad.Pressed(PB_X) || g_pad.Pressed(PB_B)) { DS.logOpen = false; return true; }
        float spd = px(700.0f) * (float)g_pad.dt;
        if (fabsf(g_pad.ry) > 0.2f) DS.logScroll -= g_pad.ry * spd;
        if (fabsf(g_pad.ly) > 0.2f) DS.logScroll -= g_pad.ly * spd;
        if (g_pad.Repeat(PB_DUP)) DS.logScroll -= px(90.0f);
        if (g_pad.Repeat(PB_DDOWN)) DS.logScroll += px(90.0f);
        if (g_pad.Repeat(PB_LB)) DS.logScroll -= px(340.0f);
        if (g_pad.Repeat(PB_RB)) DS.logScroll += px(340.0f);
        return true;
    }
    if (g_pad.Pressed(PB_X)) { DS.logOpen = true; DS.logSnapBottom = true; return true; }
    int n = ReplyCount();
    if (n > 0) {
        if (g_pad.Repeat(PB_DUP) || g_pad.Repeat(PB_LUP)) DS.sel = (DS.sel + n - 1) % n;
        if (g_pad.Repeat(PB_DDOWN) || g_pad.Repeat(PB_LDOWN)) DS.sel = (DS.sel + 1) % n;
        static int lastSel = -1;
        if (DS.sel != lastSel) { lastSel = DS.sel; Log("dialog highlight %d", DS.sel); }
        if (g_pad.Pressed(PB_A)) Select(DS.sel);
    } else if (g_pad.Pressed(PB_A)) {
        Select(-3);
    }
    if (g_pad.Pressed(PB_B)) Select(-3);
    return true;
}

void Dialog_Draw() {
    if (!Dialog_Active()) return;
    float t = (float)fmin(1.0, (g_pad.now - DS.openTime) / 0.18);
    float ease = 1 - (1 - t) * (1 - t);
    float a = ease;
    if (DS.logOpen) { DrawLogOverlay(a); return; }
    float w = fminf(px(1280), W() - px(80));
    float x = (W() - w) * 0.5f;
    float port = px(150);
    float pad = px(28);
    float textX = x + pad + port + px(26);
    float textW = w - (textX - x) - pad;
    float fsText = px(27), fsReply = px(25);
    // measure
    float textH = TextWrap(FONT_BODY, fsText, 0, 0, textW, DS.text.c_str(), Theme::Text, 0, 1.18f, true);
    int n = ReplyCount();
    std::vector<float> rh(n);
    float repliesH = 0;
    for (int i = 0; i < n; i++) {
        rh[i] = TextWrap(FONT_BODY, fsReply, 0, 0, textW - px(56), DS.replies[i].c_str(), Theme::Text, 0, 1.12f, true) + px(14);
        repliesH += rh[i] + px(4);
    }
    if (n == 0) repliesH = px(46);
    float maxReplies = H() * 0.36f;
    float shownReplies = fminf(repliesH, maxReplies);
    float h = pad + px(40) + textH + px(22) + shownReplies + pad;
    float portH = port * 400.0f / 256.0f;                  // the whole picture (top 400 of 512 rows)
    if (h < portH + pad * 2) h = portH + pad * 2;
    float y = H() - h - px(96) + (1 - ease) * px(40);
    UIK::Panel(x, y, w, h, px(18), a);
    // portrait
    void* sp = GetObj(DS.speaker);
    uint32_t tex = sp ? GD::PortraitTex(sp, 'h') : 0;
    float py = y + pad;
    if (tex) {
        ImageRounded(tex, x + pad, py, port, portH, px(12), Col(255, 255, 255, (int)(255 * a)), 0, 0, 1, 400.0f / 512.0f);
        RoundRectBorder(x + pad, py, port, portH, px(12), px(1.5f), Theme::Line.alpha(a));
    } else {
        RoundRect(x + pad, py, port, port, px(12), Col(40, 34, 28, (int)(220 * a)));
        TextCentered(FONT_TITLE, px(64), x + pad + port * 0.5f, py + port * 0.2f, DS.name.empty() ? "?" : DS.name.substr(0, 1).c_str(), Theme::GoldDim.alpha(a));
    }
    // name + text
    Text(FONT_TITLE, px(30), textX, y + pad - px(4), DS.name.c_str(), Theme::Gold.alpha(a));
    float ty = y + pad + px(40);
    // reveal text over time (typewriter, fast)
    TextWrap(FONT_BODY, fsText, textX, ty, textW, DS.text.c_str(), Theme::Text.alpha(a), 0, 1.18f);
    ty += textH + px(10);
    RoundRect(textX, ty, textW, px(1), 0, Theme::Line.alpha(0.6f * a));
    ty += px(12);
    // replies
    PushClip(textX - px(8), ty - px(2), textW + px(16), shownReplies + px(6));
    // keep selection visible
    float selTop = 0;
    for (int i = 0; i < DS.sel && i < n; i++) selTop += rh[i] + px(4);
    float offset = 0;
    if (n && selTop + rh[DS.sel] > shownReplies) offset = selTop + rh[DS.sel] - shownReplies;
    float ry = ty - offset;
    for (int i = 0; i < n; i++) {
        bool sel = i == DS.sel;
        UIK::RowSel(textX - px(6), ry, textW + px(12), rh[i], sel);
        char num[8]; snprintf(num, sizeof num, "%d", i + 1);
        if (sel) UIK::Glyph(GL_A, textX + px(4), ry + px(6), px(28), a);
        else TextCentered(FONT_BODY_BOLD, px(20), textX + px(18), ry + px(9), num, Theme::TextFaint.alpha(a));
        TextWrap(FONT_BODY, fsReply, textX + px(48), ry + px(7), textW - px(56), DS.replies[i].c_str(),
                 sel ? Col(255, 244, 222).alpha(a) : Theme::TextDim.alpha(a), 0, 1.12f);
        ry += rh[i] + px(4);
    }
    if (n == 0) {
        UIK::Hint(GL_A, DS.hasReplies ? "End conversation" : "Continue", textX, ty + px(6), px(30), a);
    }
    PopClip();
    // hints
    HintItem hints[4]; int hn = 0;
    if (n > 0) { hints[hn++] = {GL_DPAD, "Choose"}; hints[hn++] = {GL_A, "Reply"}; }
    hints[hn++] = {GL_X, "Log"};
    hints[hn++] = {GL_B, "Leave"};
    UI_DrawHints(hints, hn, a);
}
