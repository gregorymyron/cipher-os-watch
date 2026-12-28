#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "esp_timer.h"
#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

int s_game_mode = 0; // 0=Breaker, 1=Reflex, 2=Simon
lv_obj_t *s_tab_btns[3] = {};
lv_obj_t *s_views[3] = {};

// === GAME 0: NEON BREAKER ===
constexpr int ARENA_W = 386;
constexpr int ARENA_H = 310;
constexpr int BRICK_ROWS = 4;
constexpr int BRICK_COLS = 7;
constexpr int BRICK_W = 48;
constexpr int BRICK_H = 18;
constexpr int BRICK_GAP = 5;
constexpr int PADDLE_W = 84;
constexpr int PADDLE_H = 14;
constexpr int BALL_SZ = 14;

lv_obj_t *s_arena = nullptr;
lv_obj_t *s_hud = nullptr;
lv_obj_t *s_paddle = nullptr;
lv_obj_t *s_ball = nullptr;
lv_obj_t *s_bricks[BRICK_ROWS][BRICK_COLS] = {};
lv_obj_t *s_overlay_lbl = nullptr;

bool s_brick_alive[BRICK_ROWS][BRICK_COLS] = {};
float s_pad_x = (ARENA_W - PADDLE_W) * 0.5f;
float s_ball_x = ARENA_W * 0.5f;
float s_ball_y = 240.0f;
float s_vx = 4.2f;
float s_vy = -4.6f;
int s_score = 0;
int s_high = 0;
int s_lives = 3;
int s_level = 1;
bool s_running = false;
bool s_touch_drag = false;

// === GAME 1: REFLEX TIMER ===
enum class ReflexState { Idle, Waiting, Go, Result };
ReflexState s_rfx_state = ReflexState::Idle;
int64_t s_rfx_go_us = 0;
int s_rfx_best_ms = 0;
lv_obj_t *s_rfx_pad = nullptr;
lv_obj_t *s_rfx_title = nullptr;
lv_obj_t *s_rfx_sub = nullptr;

// === GAME 2: CYBER SIMON ===
lv_obj_t *s_simon_pads[4] = {};
lv_obj_t *s_simon_hud = nullptr;
lv_obj_t *s_simon_btn = nullptr;
std::vector<int> s_simon_seq;
int s_simon_play_idx = 0;
int s_simon_input_idx = 0;
int s_simon_best = 0;
int s_simon_lit_pad = -1;
int64_t s_simon_next_us = 0;
bool s_simon_showing = false;
bool s_simon_playing = false;

constexpr uint32_t SIMON_DIM[4]  = {0x09242E, 0x092B19, 0x2E2106, 0x2E0913};
constexpr uint32_t SIMON_LIT[4]  = {COL_CYAN, COL_GREEN, COL_AMBER, COL_RED};
constexpr float SIMON_FREQ[4]    = {523.25f, 659.25f, 783.99f, 987.77f};

void updateBreakerHud()
{
    if (!s_hud) return;
    lv_label_set_text_fmt(s_hud, "SCORE:%d  BEST:%d  LIVES:%d  LV:%d", s_score, s_high, s_lives, s_level);
}

void resetBricks()
{
    for (int r = 0; r < BRICK_ROWS; ++r) {
        for (int c = 0; c < BRICK_COLS; ++c) {
            s_brick_alive[r][c] = true;
            if (s_bricks[r][c]) lv_obj_remove_flag(s_bricks[r][c], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void resetBall()
{
    s_ball_x = s_pad_x + PADDLE_W * 0.5f;
    s_ball_y = ARENA_H - 48.0f;
    float spd = 4.2f + (s_level - 1) * 0.6f;
    s_vx = (s_score % 2 == 0) ? spd : -spd;
    s_vy = -spd * 1.1f;
}

void saveHighScores()
{
    auto cfg = ConfigStore::instance().get();
    bool changed = false;
    if (s_score > cfg.arcade_high_score) {
        cfg.arcade_high_score = s_score;
        s_high = s_score;
        changed = true;
    }
    if (s_rfx_best_ms > 0 && (cfg.reflex_best_ms == 0 || s_rfx_best_ms < cfg.reflex_best_ms)) {
        cfg.reflex_best_ms = s_rfx_best_ms;
        changed = true;
    }
    if (s_simon_best > cfg.simon_best_lvl) {
        cfg.simon_best_lvl = s_simon_best;
        changed = true;
    }
    if (changed) ConfigStore::instance().update(cfg);
}

void startNewBreaker()
{
    s_score = 0;
    s_lives = 3;
    s_level = 1;
    s_pad_x = (ARENA_W - PADDLE_W) * 0.5f;
    resetBricks();
    resetBall();
    s_running = true;
    if (s_overlay_lbl) lv_obj_add_flag(s_overlay_lbl, LV_OBJ_FLAG_HIDDEN);
    updateBreakerHud();
    BoardHal::instance().haptic(HapticPattern::Success);
    AudioEngine::instance().playBeepAsync(660.0f, 55);
}

void onArenaTouch(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (!s_running) {
        if (code == LV_EVENT_CLICKED) startNewBreaker();
        return;
    }
    if (code == LV_EVENT_PRESSING) {
        lv_indev_t *indev = lv_indev_active();
        if (!indev) return;
        lv_point_t pt = {};
        lv_indev_get_point(indev, &pt);
        s_touch_drag = true;
        s_pad_x = std::clamp(static_cast<float>(pt.x - 12 - PADDLE_W / 2), 4.0f,
                             static_cast<float>(ARENA_W - PADDLE_W - 4));
    } else if (code == LV_EVENT_RELEASED) {
        s_touch_drag = false;
    }
}

void onReflexTap(lv_event_t *)
{
    int64_t now = esp_timer_get_time();
    if (s_rfx_state == ReflexState::Idle || s_rfx_state == ReflexState::Result) {
        s_rfx_state = ReflexState::Waiting;
        int delay_ms = 1400 + (std::rand() % 2400);
        s_rfx_go_us = now + static_cast<int64_t>(delay_ms) * 1000LL;
        lv_obj_set_style_bg_color(s_rfx_pad, lv_color_hex(0x3B0914), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_rfx_pad, lv_color_hex(COL_RED), LV_PART_MAIN);
        lv_label_set_text(s_rfx_title, "WAIT FOR GREEN...");
        lv_label_set_text(s_rfx_sub, "Don't flinch!");
        BoardHal::instance().haptic(HapticPattern::Click);
    } else if (s_rfx_state == ReflexState::Waiting) {
        s_rfx_state = ReflexState::Result;
        lv_obj_set_style_bg_color(s_rfx_pad, lv_color_hex(0x2B1D05), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_rfx_pad, lv_color_hex(COL_AMBER), LV_PART_MAIN);
        lv_label_set_text(s_rfx_title, "TOO EARLY!");
        lv_label_set_text(s_rfx_sub, "Tap to try again");
        BoardHal::instance().haptic(HapticPattern::Error);
        AudioEngine::instance().playBeepAsync(220.0f, 120);
    } else if (s_rfx_state == ReflexState::Go) {
        int ms = static_cast<int>((now - s_rfx_go_us) / 1000LL);
        s_rfx_state = ReflexState::Result;
        bool new_rec = (s_rfx_best_ms == 0 || ms < s_rfx_best_ms);
        if (new_rec) {
            s_rfx_best_ms = ms;
            saveHighScores();
        }
        lv_obj_set_style_bg_color(s_rfx_pad, lv_color_hex(0x091A2B), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_rfx_pad, lv_color_hex(COL_CYAN), LV_PART_MAIN);
        lv_label_set_text_fmt(s_rfx_title, "%d ms", ms);
        lv_label_set_text_fmt(s_rfx_sub, "%s  |  BEST: %d ms\nTap to play again",
                              new_rec ? "NEW RECORD!" : (ms < 230 ? "CYBORG REFLEXES!" : "NICE!"),
                              s_rfx_best_ms);
        BoardHal::instance().haptic(HapticPattern::Success);
        AudioEngine::instance().playBeepAsync(new_rec ? 1174.0f : 880.0f, 80);
    }
}

void setSimonPadLit(int idx, bool lit)
{
    if (idx < 0 || idx > 3 || !s_simon_pads[idx]) return;
    lv_obj_set_style_bg_color(s_simon_pads[idx], lv_color_hex(lit ? SIMON_LIT[idx] : SIMON_DIM[idx]), LV_PART_MAIN);
}

void startSimonRound()
{
    s_simon_seq.push_back(std::rand() % 4);
    s_simon_play_idx = 0;
    s_simon_input_idx = 0;
    s_simon_showing = true;
    s_simon_lit_pad = -1;
    s_simon_next_us = esp_timer_get_time() + 450000LL;
    if (s_simon_hud) {
        lv_label_set_text_fmt(s_simon_hud, "LEVEL %zu  |  WATCH...  (BEST %d)", s_simon_seq.size(), s_simon_best);
    }
}

void onSimonStart(lv_event_t *)
{
    BoardHal::instance().haptic(HapticPattern::Click);
    s_simon_seq.clear();
    s_simon_playing = true;
    for (int i = 0; i < 4; ++i) setSimonPadLit(i, false);
    startSimonRound();
}

void onSimonPadTap(lv_event_t *e)
{
    if (!s_simon_playing || s_simon_showing) return;
    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    setSimonPadLit(idx, true);
    s_simon_lit_pad = idx;
    s_simon_next_us = esp_timer_get_time() + 180000LL;
    AudioEngine::instance().playBeepAsync(SIMON_FREQ[idx], 85);
    BoardHal::instance().hapticPulseMs(20);

    if (idx == s_simon_seq[s_simon_input_idx]) {
        s_simon_input_idx++;
        if (s_simon_input_idx >= static_cast<int>(s_simon_seq.size())) {
            int cleared = static_cast<int>(s_simon_seq.size());
            if (cleared > s_simon_best) {
                s_simon_best = cleared;
                saveHighScores();
            }
            if (s_simon_hud) {
                lv_label_set_text_fmt(s_simon_hud, "NICE! NEXT LEVEL...  (BEST %d)", s_simon_best);
            }
            startSimonRound();
        }
    } else {
        s_simon_playing = false;
        BoardHal::instance().haptic(HapticPattern::Error);
        AudioEngine::instance().playBeepAsync(180.0f, 180);
        if (s_simon_hud) {
            lv_label_set_text_fmt(s_simon_hud, "GAME OVER AT LV.%zu  |  BEST %d", s_simon_seq.size(), s_simon_best);
        }
    }
}

void switchGame(int idx)
{
    s_game_mode = idx;
    s_running = false;
    s_simon_playing = false;
    s_simon_showing = false;
    for (int i = 0; i < 3; ++i) {
        if (s_views[i]) {
            if (i == idx) lv_obj_remove_flag(s_views[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_views[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (s_tab_btns[i]) {
            lv_obj_set_style_bg_color(s_tab_btns[i], lv_color_hex(i == idx ? 0x16293D : COL_CARD_ALT), LV_PART_MAIN);
            lv_obj_set_style_border_width(s_tab_btns[i], i == idx ? 2 : 1, LV_PART_MAIN);
        }
    }
}

void onTabClick(lv_event_t *e)
{
    int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    BoardHal::instance().haptic(HapticPattern::Click);
    switchGame(idx);
}

void gameTick(lv_timer_t *)
{
    int64_t now = esp_timer_get_time();

    if (s_game_mode == 1 && s_rfx_state == ReflexState::Waiting && now >= s_rfx_go_us) {
        s_rfx_state = ReflexState::Go;
        s_rfx_go_us = now;
        lv_obj_set_style_bg_color(s_rfx_pad, lv_color_hex(0x00C853), LV_PART_MAIN);
        lv_obj_set_style_border_color(s_rfx_pad, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
        lv_label_set_text(s_rfx_title, "TAP NOW!!");
        lv_label_set_text(s_rfx_sub, "GO! GO! GO!");
        BoardHal::instance().hapticPulseMs(35);
        AudioEngine::instance().playBeepAsync(1046.0f, 55);
        return;
    }

    if (s_game_mode == 2) {
        if (s_simon_showing && now >= s_simon_next_us) {
            if (s_simon_lit_pad >= 0) {
                setSimonPadLit(s_simon_lit_pad, false);
                s_simon_lit_pad = -1;
                s_simon_play_idx++;
                if (s_simon_play_idx >= static_cast<int>(s_simon_seq.size())) {
                    s_simon_showing = false;
                    if (s_simon_hud) {
                        lv_label_set_text_fmt(s_simon_hud, "LEVEL %zu  |  YOUR TURN!", s_simon_seq.size());
                    }
                } else {
                    s_simon_next_us = now + 220000LL;
                }
            } else if (s_simon_play_idx < static_cast<int>(s_simon_seq.size())) {
                int p = s_simon_seq[s_simon_play_idx];
                s_simon_lit_pad = p;
                setSimonPadLit(p, true);
                AudioEngine::instance().playBeepAsync(SIMON_FREQ[p], 160);
                BoardHal::instance().hapticPulseMs(18);
                s_simon_next_us = now + 380000LL;
            }
        } else if (!s_simon_showing && s_simon_lit_pad >= 0 && now >= s_simon_next_us) {
            setSimonPadLit(s_simon_lit_pad, false);
            s_simon_lit_pad = -1;
        }
        return;
    }

    if (s_game_mode != 0 || !s_arena || !s_paddle || !s_ball) return;

    // Breaker Tick
    if (!s_touch_drag) {
        auto im = BoardHal::instance().getImu();
        if (std::fabs(im.roll) > 2.0f) {
            s_pad_x += im.roll * 0.45f;
            s_pad_x = std::clamp(s_pad_x, 4.0f, static_cast<float>(ARENA_W - PADDLE_W - 4));
        }
    }
    lv_obj_set_pos(s_paddle, static_cast<int>(s_pad_x), ARENA_H - 26);

    if (!s_running) {
        lv_obj_set_pos(s_ball, static_cast<int>(s_pad_x + PADDLE_W / 2 - BALL_SZ / 2), ARENA_H - 44);
        return;
    }

    s_ball_x += s_vx;
    s_ball_y += s_vy;

    if (s_ball_x <= 2.0f) {
        s_ball_x = 2.0f;
        s_vx = std::fabs(s_vx);
        AudioEngine::instance().playBeepAsync(420.0f, 25);
    } else if (s_ball_x >= ARENA_W - BALL_SZ - 2.0f) {
        s_ball_x = ARENA_W - BALL_SZ - 2.0f;
        s_vx = -std::fabs(s_vx);
        AudioEngine::instance().playBeepAsync(420.0f, 25);
    }
    if (s_ball_y <= 2.0f) {
        s_ball_y = 2.0f;
        s_vy = std::fabs(s_vy);
        AudioEngine::instance().playBeepAsync(520.0f, 25);
    }

    float pad_top = ARENA_H - 26.0f;
    if (s_vy > 0 && s_ball_y + BALL_SZ >= pad_top && s_ball_y <= pad_top + PADDLE_H &&
        s_ball_x + BALL_SZ >= s_pad_x && s_ball_x <= s_pad_x + PADDLE_W) {
        s_ball_y = pad_top - BALL_SZ;
        s_vy = -std::fabs(s_vy);
        float hit_pos = ((s_ball_x + BALL_SZ * 0.5f) - (s_pad_x + PADDLE_W * 0.5f)) / (PADDLE_W * 0.5f);
        s_vx = std::clamp(hit_pos * 6.5f, -7.0f, 7.0f);
        BoardHal::instance().hapticPulseMs(16);
        AudioEngine::instance().playBeepAsync(740.0f, 30);
    }

    int alive_cnt = 0;
    bool hit_brick = false;
    for (int r = 0; r < BRICK_ROWS; ++r) {
        for (int c = 0; c < BRICK_COLS; ++c) {
            if (!s_brick_alive[r][c]) continue;
            alive_cnt++;
            if (hit_brick) continue;
            int bx = 10 + c * (BRICK_W + BRICK_GAP);
            int by = 14 + r * (BRICK_H + BRICK_GAP);
            if (s_ball_x + BALL_SZ >= bx && s_ball_x <= bx + BRICK_W &&
                s_ball_y + BALL_SZ >= by && s_ball_y <= by + BRICK_H) {
                s_brick_alive[r][c] = false;
                if (s_bricks[r][c]) lv_obj_add_flag(s_bricks[r][c], LV_OBJ_FLAG_HIDDEN);
                s_vy = -s_vy;
                s_score += (BRICK_ROWS - r) * 10;
                if (s_score > s_high) s_high = s_score;
                hit_brick = true;
                alive_cnt--;
                BoardHal::instance().hapticPulseMs(22);
                AudioEngine::instance().playBeepAsync(880.0f + (BRICK_ROWS - r) * 140.0f, 35);
                updateBreakerHud();
            }
        }
    }

    if (alive_cnt == 0) {
        s_level++;
        s_score += 100;
        saveHighScores();
        resetBricks();
        resetBall();
        BoardHal::instance().haptic(HapticPattern::Success);
        AudioEngine::instance().playBeepAsync(1320.0f, 110);
        UiManager::instance().showToast("LEVEL UP!", COL_GREEN);
        updateBreakerHud();
    }

    if (s_ball_y > ARENA_H) {
        s_lives--;
        BoardHal::instance().haptic(HapticPattern::Error);
        AudioEngine::instance().playBeepAsync(220.0f, 140);
        if (s_lives <= 0) {
            s_running = false;
            saveHighScores();
            if (s_overlay_lbl) {
                lv_label_set_text_fmt(s_overlay_lbl, "GAME OVER  |  SCORE %d\nTAP TO PLAY AGAIN", s_score);
                lv_obj_remove_flag(s_overlay_lbl, LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            resetBall();
        }
        updateBreakerHud();
    }

    lv_obj_set_pos(s_ball, static_cast<int>(s_ball_x), static_cast<int>(s_ball_y));
}

void onExitArcade()
{
    saveHighScores();
    s_running = false;
    s_simon_playing = false;
    s_simon_showing = false;
    s_arena = s_hud = s_paddle = s_ball = s_overlay_lbl = nullptr;
    s_rfx_pad = s_rfx_title = s_rfx_sub = nullptr;
    s_simon_hud = s_simon_btn = nullptr;
    for (auto &b : s_tab_btns) b = nullptr;
    for (auto &v : s_views) v = nullptr;
    for (auto &p : s_simon_pads) p = nullptr;
    for (auto &row : s_bricks) {
        for (auto &b : row) b = nullptr;
    }
}

} // namespace

AppScreen buildArcadeApp(lv_obj_t *parent)
{
    auto cfg = ConfigStore::instance().get();
    s_high = cfg.arcade_high_score;
    s_rfx_best_ms = cfg.reflex_best_ms;
    s_simon_best = cfg.simon_best_lvl;
    s_running = false;
    s_touch_drag = false;
    s_rfx_state = ReflexState::Idle;
    s_simon_playing = false;
    s_simon_showing = false;

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 10, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    // 3-Game Switcher Row
    const char *tab_names[3] = {"BREAKER", "REFLEX", "SIMON"};
    const uint32_t tab_cols[3] = {COL_RED, COL_GREEN, COL_CYAN};
    for (int i = 0; i < 3; ++i) {
        s_tab_btns[i] = makeButton(root, tab_names[i], 124, 34, tab_cols[i], COL_CARD_ALT, &lv_font_montserrat_14);
        lv_obj_set_pos(s_tab_btns[i], i * 133, 0);
        lv_obj_add_event_cb(s_tab_btns[i], onTabClick, LV_EVENT_CLICKED, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
    }

    // === VIEW 0: NEON BREAKER ===
    s_views[0] = lv_obj_create(root);
    lv_obj_set_size(s_views[0], SCREEN_W - 20, BODY_H - 60);
    lv_obj_set_pos(s_views[0], 0, 40);
    lv_obj_set_style_bg_opa(s_views[0], LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_views[0], 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_views[0], 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_views[0], LV_OBJ_FLAG_SCROLLABLE);

    s_hud = makeLabel(s_views[0], "SCORE:0  BEST:0  LIVES:3  LV:1", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_align(s_hud, LV_ALIGN_TOP_MID, 0, 0);

    s_arena = lv_obj_create(s_views[0]);
    lv_obj_set_size(s_arena, ARENA_W, ARENA_H);
    lv_obj_set_pos(s_arena, 2, 24);
    lv_obj_set_style_bg_color(s_arena, lv_color_hex(0x04070E), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_arena, lv_color_hex(accentPrimary()), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_arena, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_arena, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_arena, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_arena, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_arena, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_arena, onArenaTouch, LV_EVENT_ALL, nullptr);

    const uint32_t row_cols[BRICK_ROWS] = {COL_RED, COL_AMBER, COL_CYAN, COL_GREEN};
    for (int r = 0; r < BRICK_ROWS; ++r) {
        for (int c = 0; c < BRICK_COLS; ++c) {
            lv_obj_t *br = lv_obj_create(s_arena);
            lv_obj_set_size(br, BRICK_W, BRICK_H);
            lv_obj_set_pos(br, 10 + c * (BRICK_W + BRICK_GAP), 14 + r * (BRICK_H + BRICK_GAP));
            lv_obj_set_style_bg_color(br, lv_color_hex(row_cols[r]), LV_PART_MAIN);
            lv_obj_set_style_border_width(br, 0, LV_PART_MAIN);
            lv_obj_set_style_radius(br, 4, LV_PART_MAIN);
            lv_obj_clear_flag(br, LV_OBJ_FLAG_CLICKABLE);
            s_bricks[r][c] = br;
            s_brick_alive[r][c] = true;
        }
    }

    s_paddle = lv_obj_create(s_arena);
    lv_obj_set_size(s_paddle, PADDLE_W, PADDLE_H);
    lv_obj_set_pos(s_paddle, static_cast<int>(s_pad_x), ARENA_H - 26);
    lv_obj_set_style_bg_color(s_paddle, lv_color_hex(accentPrimary()), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_paddle, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_paddle, 7, LV_PART_MAIN);
    lv_obj_clear_flag(s_paddle, LV_OBJ_FLAG_CLICKABLE);

    s_ball = lv_obj_create(s_arena);
    lv_obj_set_size(s_ball, BALL_SZ, BALL_SZ);
    lv_obj_set_style_bg_color(s_ball, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_ball, lv_color_hex(COL_AMBER), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_ball, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ball, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_ball, LV_OBJ_FLAG_CLICKABLE);

    s_overlay_lbl = makeLabel(s_arena, "NEON BREAKER\nTILT WRIST OR DRAG\nTAP TO START!",
                              &lv_font_montserrat_18, COL_TEXT);
    lv_obj_set_style_text_align(s_overlay_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(s_overlay_lbl);
    lv_obj_clear_flag(s_overlay_lbl, LV_OBJ_FLAG_CLICKABLE);

    // === VIEW 1: MILLISECOND REFLEX TIMER ===
    s_views[1] = lv_obj_create(root);
    lv_obj_set_size(s_views[1], SCREEN_W - 20, BODY_H - 60);
    lv_obj_set_pos(s_views[1], 0, 40);
    lv_obj_set_style_bg_opa(s_views[1], LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_views[1], 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_views[1], 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_views[1], LV_OBJ_FLAG_SCROLLABLE);

    s_rfx_pad = lv_obj_create(s_views[1]);
    lv_obj_set_size(s_rfx_pad, SCREEN_W - 36, 316);
    lv_obj_align(s_rfx_pad, LV_ALIGN_CENTER, 0, 4);
    lv_obj_set_style_bg_color(s_rfx_pad, lv_color_hex(0x0B1524), LV_PART_MAIN);
    lv_obj_set_style_border_color(s_rfx_pad, lv_color_hex(COL_GREEN), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_rfx_pad, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_rfx_pad, 18, LV_PART_MAIN);
    lv_obj_clear_flag(s_rfx_pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_rfx_pad, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_rfx_pad, onReflexTap, LV_EVENT_PRESSED, nullptr);

    s_rfx_title = makeLabel(s_rfx_pad, "REFLEX TEST", &lv_font_montserrat_36, COL_TEXT);
    lv_obj_align(s_rfx_title, LV_ALIGN_CENTER, 0, -24);
    lv_obj_clear_flag(s_rfx_title, LV_OBJ_FLAG_CLICKABLE);

    char rbuf[72];
    if (s_rfx_best_ms > 0) std::snprintf(rbuf, sizeof(rbuf), "BEST: %d ms\nTap anywhere to start!", s_rfx_best_ms);
    else std::snprintf(rbuf, sizeof(rbuf), "Tap to start -> tap instantly on GREEN!");
    s_rfx_sub = makeLabel(s_rfx_pad, rbuf, &lv_font_montserrat_16, COL_MUTED);
    lv_obj_set_style_text_align(s_rfx_sub, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_rfx_sub, LV_ALIGN_CENTER, 0, 46);
    lv_obj_clear_flag(s_rfx_sub, LV_OBJ_FLAG_CLICKABLE);

    // === VIEW 2: CYBER SIMON SAYS ===
    s_views[2] = lv_obj_create(root);
    lv_obj_set_size(s_views[2], SCREEN_W - 20, BODY_H - 60);
    lv_obj_set_pos(s_views[2], 0, 40);
    lv_obj_set_style_bg_opa(s_views[2], LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_views[2], 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_views[2], 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_views[2], LV_OBJ_FLAG_SCROLLABLE);

    s_simon_hud = makeLabel(s_views[2], "CYBER SIMON  |  TAP START", &lv_font_montserrat_14, COL_CYAN);
    lv_obj_align(s_simon_hud, LV_ALIGN_TOP_MID, 0, 0);

    for (int i = 0; i < 4; ++i) {
        int col = i % 2;
        int row = i / 2;
        lv_obj_t *pad = lv_button_create(s_views[2]);
        lv_obj_set_size(pad, 178, 118);
        lv_obj_set_pos(pad, 12 + col * 188, 28 + row * 128);
        lv_obj_set_style_bg_color(pad, lv_color_hex(SIMON_DIM[i]), LV_PART_MAIN);
        lv_obj_set_style_border_color(pad, lv_color_hex(SIMON_LIT[i]), LV_PART_MAIN);
        lv_obj_set_style_border_width(pad, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(pad, 16, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(pad, 0, LV_PART_MAIN);
        lv_obj_add_event_cb(pad, onSimonPadTap, LV_EVENT_PRESSED, reinterpret_cast<void *>(static_cast<intptr_t>(i)));
        s_simon_pads[i] = pad;
    }

    s_simon_btn = makeButton(s_views[2], "START SIMON", 220, 44, COL_GREEN, 0x0A2418, &lv_font_montserrat_16);
    lv_obj_align(s_simon_btn, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_event_cb(s_simon_btn, onSimonStart, LV_EVENT_CLICKED, nullptr);

    updateBreakerHud();
    switchGame(0);
    lv_timer_t *tmr = lv_timer_create(gameTick, 33, nullptr);
    return {root, tmr, onExitArcade};
}

} // namespace cipher::ui
