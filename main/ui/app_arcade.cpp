#include "ui/ui_manager.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "hal/board_hal.hpp"
#include "services/audio_engine.hpp"
#include "services/config_store.hpp"

namespace cipher::ui {

namespace {

constexpr int ARENA_W = 386;
constexpr int ARENA_H = 380;
constexpr int BRICK_ROWS = 4;
constexpr int BRICK_COLS = 7;
constexpr int BRICK_W = 48;
constexpr int BRICK_H = 20;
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
float s_ball_y = 260.0f;
float s_vx = 4.2f;
float s_vy = -4.6f;
int s_score = 0;
int s_high = 0;
int s_lives = 3;
int s_level = 1;
bool s_running = false;
bool s_touch_drag = false;

void updateHud()
{
    if (!s_hud) return;
    lv_label_set_text_fmt(s_hud, "SCORE: %d   BEST: %d   LIVES: %d   LV:%d",
                          s_score, s_high, s_lives, s_level);
}

void resetBricks()
{
    for (int r = 0; r < BRICK_ROWS; ++r) {
        for (int c = 0; c < BRICK_COLS; ++c) {
            s_brick_alive[r][c] = true;
            if (s_bricks[r][c]) {
                lv_obj_remove_flag(s_bricks[r][c], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

void resetBall()
{
    s_ball_x = s_pad_x + PADDLE_W * 0.5f;
    s_ball_y = ARENA_H - 52.0f;
    float spd = 4.2f + (s_level - 1) * 0.6f;
    s_vx = (s_score % 2 == 0) ? spd : -spd;
    s_vy = -spd * 1.1f;
}

void saveHighScore()
{
    if (s_score > s_high) {
        s_high = s_score;
        auto cfg = ConfigStore::instance().get();
        cfg.arcade_high_score = s_high;
        ConfigStore::instance().update(cfg);
    }
}

void startNewGame()
{
    s_score = 0;
    s_lives = 3;
    s_level = 1;
    s_pad_x = (ARENA_W - PADDLE_W) * 0.5f;
    resetBricks();
    resetBall();
    s_running = true;
    if (s_overlay_lbl) lv_obj_add_flag(s_overlay_lbl, LV_OBJ_FLAG_HIDDEN);
    updateHud();
    BoardHal::instance().haptic(HapticPattern::Success);
    AudioEngine::instance().playBeepAsync(660.0f, 55);
}

void onArenaTouch(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (!s_running) {
        if (code == LV_EVENT_CLICKED) startNewGame();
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

void gameTick(lv_timer_t *)
{
    if (!s_arena || !s_paddle || !s_ball) return;

    // Tilt control via QMI8658 IMU roll (when not dragging finger)
    if (!s_touch_drag) {
        auto im = BoardHal::instance().getImu();
        if (std::fabs(im.roll) > 2.0f) {
            s_pad_x += im.roll * 0.45f;
            s_pad_x = std::clamp(s_pad_x, 4.0f, static_cast<float>(ARENA_W - PADDLE_W - 4));
        }
    }
    lv_obj_set_pos(s_paddle, static_cast<int>(s_pad_x), ARENA_H - 28);

    if (!s_running) {
        lv_obj_set_pos(s_ball, static_cast<int>(s_pad_x + PADDLE_W / 2 - BALL_SZ / 2), ARENA_H - 46);
        return;
    }

    s_ball_x += s_vx;
    s_ball_y += s_vy;

    // Wall bounces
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

    // Paddle bounce
    float pad_top = ARENA_H - 28.0f;
    if (s_vy > 0 && s_ball_y + BALL_SZ >= pad_top && s_ball_y <= pad_top + PADDLE_H &&
        s_ball_x + BALL_SZ >= s_pad_x && s_ball_x <= s_pad_x + PADDLE_W) {
        s_ball_y = pad_top - BALL_SZ;
        s_vy = -std::fabs(s_vy);
        float hit_pos = ((s_ball_x + BALL_SZ * 0.5f) - (s_pad_x + PADDLE_W * 0.5f)) / (PADDLE_W * 0.5f);
        s_vx = std::clamp(hit_pos * 6.5f, -7.0f, 7.0f);
        BoardHal::instance().hapticPulseMs(16);
        AudioEngine::instance().playBeepAsync(740.0f, 30);
    }

    // Brick collision
    int alive_cnt = 0;
    bool hit_brick = false;
    for (int r = 0; r < BRICK_ROWS; ++r) {
        for (int c = 0; c < BRICK_COLS; ++c) {
            if (!s_brick_alive[r][c]) continue;
            alive_cnt++;
            if (hit_brick) continue;
            int bx = 10 + c * (BRICK_W + BRICK_GAP);
            int by = 18 + r * (BRICK_H + BRICK_GAP);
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
                updateHud();
            }
        }
    }

    if (alive_cnt == 0) {
        s_level++;
        s_score += 100;
        saveHighScore();
        resetBricks();
        resetBall();
        BoardHal::instance().haptic(HapticPattern::Success);
        AudioEngine::instance().playBeepAsync(1320.0f, 110);
        UiManager::instance().showToast("LEVEL UP!", COL_GREEN);
        updateHud();
    }

    // Missed ball
    if (s_ball_y > ARENA_H) {
        s_lives--;
        BoardHal::instance().haptic(HapticPattern::Error);
        AudioEngine::instance().playBeepAsync(220.0f, 140);
        if (s_lives <= 0) {
            s_running = false;
            saveHighScore();
            if (s_overlay_lbl) {
                lv_label_set_text_fmt(s_overlay_lbl, "GAME OVER  |  SCORE %d\nTAP SCREEN TO PLAY AGAIN", s_score);
                lv_obj_remove_flag(s_overlay_lbl, LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            resetBall();
        }
        updateHud();
    }

    lv_obj_set_pos(s_ball, static_cast<int>(s_ball_x), static_cast<int>(s_ball_y));
}

void onExitArcade()
{
    saveHighScore();
    s_running = false;
    s_arena = s_hud = s_paddle = s_ball = s_overlay_lbl = nullptr;
    for (auto &row : s_bricks) {
        for (auto &b : row) b = nullptr;
    }
}

} // namespace

AppScreen buildArcadeApp(lv_obj_t *parent)
{
    s_high = ConfigStore::instance().get().arcade_high_score;
    s_running = false;
    s_touch_drag = false;

    lv_obj_t *root = lv_obj_create(parent);
    lv_obj_set_size(root, SCREEN_W, BODY_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COL_BG), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 12, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    s_hud = makeLabel(root, "SCORE: 0   BEST: 0   LIVES: 3   LV:1", &lv_font_montserrat_14, COL_GREEN);
    lv_obj_align(s_hud, LV_ALIGN_TOP_MID, 0, 0);

    s_arena = lv_obj_create(root);
    lv_obj_set_size(s_arena, ARENA_W, ARENA_H);
    lv_obj_set_pos(s_arena, 0, 26);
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
            lv_obj_set_pos(br, 10 + c * (BRICK_W + BRICK_GAP), 18 + r * (BRICK_H + BRICK_GAP));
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
    lv_obj_set_pos(s_paddle, static_cast<int>(s_pad_x), ARENA_H - 28);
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

    s_overlay_lbl = makeLabel(s_arena, "NEON BREAKER\nTILT WRIST OR DRAG TO MOVE\nTAP TO START!",
                              &lv_font_montserrat_18, COL_TEXT);
    lv_obj_set_style_text_align(s_overlay_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(s_overlay_lbl);
    lv_obj_clear_flag(s_overlay_lbl, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *hint = makeLabel(root, "QMI8658 IMU Tilt + Touch Drag + Haptics + Synth SFX",
                               &lv_font_montserrat_12, COL_MUTED);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, 0);

    updateHud();
    lv_timer_t *tmr = lv_timer_create(gameTick, 33, nullptr);
    return {root, tmr, onExitArcade};
}

} // namespace cipher::ui
