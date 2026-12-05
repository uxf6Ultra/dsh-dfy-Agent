#ifndef TIMER_MANAGER_H
#define TIMER_MANAGER_H

#include <cstdint>
#include <string>
#include <vector>

#include <esp_timer.h>

// 计时器种类
enum class TimerKind {
    kCountdown,  // 倒计时：从指定时长递减到 0，到点响铃
    kStopwatch,  // 正计时：从 0 累加，不响铃
    kAlarm,      // 闹钟：每天/一次，在指定时刻响铃
};

enum class TimerState {
    kStopped,  // 已停止
    kRunning,  // 正在跑
    kPaused,   // 暂停（保留已计时长）
    kRinging,  // 已到点，正在响铃提醒
};

struct TimerEntry {
    int id = 0;
    TimerKind kind = TimerKind::kCountdown;
    TimerState state = TimerState::kStopped;
    std::string label;

    // 倒计时 / 正计时：使用 esp_timer 单调时钟，断网、改系统时间都不受影响
    int64_t duration_ms = 0;     // 倒计时总时长；正计时填 0
    int64_t accumulated_ms = 0;  // 暂停前累计的时长
    int64_t started_us = 0;      // 本次运行的起始单调时刻

    // 闹钟：使用系统挂钟时间（由服务器下发的时间同步）
    int alarm_hour = 0;
    int alarm_minute = 0;
    bool repeat_daily = false;
    int64_t next_fire_epoch = 0;  // 下次响铃的 Unix 秒

    // 响铃
    int64_t ring_started_us = 0;
    int64_t last_beep_us = 0;
    int beep_count = 0;
};

// 计时 / 倒计时 / 闹钟引擎。
//
// 设计要点：
//  * 完全不修改既有业务流程：只在 Application::Initialize() 里多初始化一次，
//    其余通过 MCP 工具由语音触发。
//  * 倒计时与正计时用 esp_timer 单调时钟，断网也能正常到点响铃。
//  * 闹钟持久化到 NVS，重启后仍然有效。
//  * Tick() 由 200ms 的 esp_timer 驱动，内部切回主任务执行，
//    因此操作 LVGL / 播放音频都是安全的。
class TimerManager {
public:
    static TimerManager& GetInstance() {
        static TimerManager instance;
        return instance;
    }

    TimerManager(const TimerManager&) = delete;
    TimerManager& operator=(const TimerManager&) = delete;

    // 在 Application::Initialize() 中调用一次
    void Initialize();

    // —— MCP 工具入口（都在主任务中调用）——
    // 返回新建的计时器 id，0 表示失败（超出槽位上限）
    int AddCountdown(int64_t seconds, const std::string& label);
    int AddStopwatch(const std::string& label);
    // repeat_daily 为 true 表示每天重复
    int AddAlarm(int hour, int minute, bool repeat_daily, const std::string& label);

    bool Cancel(int id);  // id == 0 表示全部取消
    bool Pause(int id);
    bool Resume(int id);
    void CancelAll();

    // 人类可读的状态 JSON，用于 MCP 返回值和调试
    std::string ToJson() const;

private:
    TimerManager() = default;
    ~TimerManager() = default;

    void Tick();
    // 待机时把剩余时间显示到状态栏；没有计时器时完全不碰屏幕
    void UpdateStatusDisplay();
    // 计时器增删后立即刷新状态栏（没有计时器时交还给官方逻辑）
    void RefreshStatusBar();
    bool GetStatusText(std::string& out) const;

    void StartRinging(TimerEntry& entry);
    void StopRinging(TimerEntry& entry);
    // 计算闹钟下一次响铃的 Unix 秒；系统时间未同步时返回 0
    static int64_t ComputeNextFire(int hour, int minute);

    std::vector<TimerEntry> entries_;
    int next_id_ = 1;
    esp_timer_handle_t tick_timer_ = nullptr;
    int64_t last_display_update_us_ = 0;
    // 状态栏当前是否由我们接管（用于退出时把 HH:MM 还给官方逻辑）
    bool status_owned_by_timer_ = false;

    void SaveAlarms();
    void LoadAlarms();

    TimerEntry* Find(int id);
    static const char* KindName(TimerKind kind);
    static const char* StateName(TimerState state);
};

#endif  // TIMER_MANAGER_H
