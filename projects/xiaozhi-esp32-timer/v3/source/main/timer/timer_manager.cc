#include "timer/timer_manager.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include <esp_log.h>

#include "application.h"
#include "audio_service.h"
#include "board.h"
#include "cjson_utils.h"
#include "display.h"
#include "mcp_server.h"
#include "settings.h"

#define TAG "TimerManager"

// 响铃节奏
static constexpr int64_t kBeepIntervalUs = 3LL * 1000 * 1000;   // 每 3 秒响一次
static constexpr int64_t kRingTimeoutUs = 60LL * 1000 * 1000;   // 最多响 60 秒
static constexpr int kMaxBeeps = 20;
static constexpr size_t kMaxTimers = 8;

// 嵌入的闹钟语音（由 main/CMakeLists.txt 的 EMBED_FILES 生成）
extern const char timer_alarm_ogg_start[] asm("_binary_timer_alarm_ogg_start");
extern const char timer_alarm_ogg_end[] asm("_binary_timer_alarm_ogg_end");

static std::string_view AlarmSound() {
    return std::string_view(timer_alarm_ogg_start,
                            static_cast<size_t>(timer_alarm_ogg_end - timer_alarm_ogg_start));
}

const char* TimerManager::KindName(TimerKind kind) {
    switch (kind) {
        case TimerKind::kCountdown:
            return "countdown";
        case TimerKind::kStopwatch:
            return "stopwatch";
        case TimerKind::kAlarm:
            return "alarm";
    }
    return "unknown";
}

const char* TimerManager::StateName(TimerState state) {
    switch (state) {
        case TimerState::kStopped:
            return "stopped";
        case TimerState::kRunning:
            return "running";
        case TimerState::kPaused:
            return "paused";
        case TimerState::kRinging:
            return "ringing";
    }
    return "unknown";
}

void TimerManager::Initialize() {
    LoadAlarms();

    esp_timer_create_args_t args = {
        .callback =
            [](void* arg) {
                auto self = static_cast<TimerManager*>(arg);
                // 回调跑在 esp_timer 任务里，切回主任务再动显示和音频
                Application::GetInstance().Schedule([self]() { self->Tick(); });
            },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "timer_manager",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &tick_timer_));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer_, 200 * 1000ULL));

    auto& mcp = McpServer::GetInstance();

    mcp.AddTool(
        "self.timer.start_countdown",
        "开始一个倒计时。到点后设备会响铃提醒，即使断网也会响。\n"
        "Use this when the user says 定个5分钟闹钟 / 倒计时10分钟 / 三分钟后提醒我.\n"
        "Args:\n"
        "  `seconds`: 倒计时总秒数（1-86400）\n"
        "  `label`: 可选，这件事叫什么，例如 泡面、开会\n"
        "Return: 全部计时器的状态 JSON。",
        PropertyList({Property("seconds", kPropertyTypeInteger, 1, 86400),
                      Property("label", kPropertyTypeString, "")}),
        [this](const PropertyList& p) -> ToolResult {
            int seconds = p["seconds"].value<int>();
            std::string label = p["label"].value<std::string>();
            if (AddCountdown(seconds, label) == 0) {
                return std::unexpected("Too many timers, cancel one first");
            }
            return ToJson();
        });

    mcp.AddTool(
        "self.timer.start_stopwatch",
        "开始一个正计时（秒表），只累计时间、到点不响铃。用于 帮我计时 / 看看用了多久.\n"
        "Args:\n"
        "  `label`: 可选，这件事叫什么\n"
        "Return: 全部计时器的状态 JSON。",
        PropertyList({Property("label", kPropertyTypeString, "")}),
        [this](const PropertyList& p) -> ToolResult {
            std::string label = p["label"].value<std::string>();
            if (AddStopwatch(label) == 0) {
                return std::unexpected("Too many timers, cancel one first");
            }
            return ToJson();
        });

    mcp.AddTool(
        "self.timer.set_alarm",
        "设置闹钟，到点后设备响铃提醒。闹钟会保存到设备里，重启后依然有效。\n"
        "Use this when the user says 明天早上7点叫我 / 每天8点提醒我 / 设个7点半的闹钟.\n"
        "Args:\n"
        "  `hour`: 24 小时制的小时（0-23）\n"
        "  `minute`: 分钟（0-59）\n"
        "  `repeat_daily`: true=每天同一时间重复；false=只响一次（默认 true）\n"
        "  `label`: 可选，闹钟备注\n"
        "Return: 全部计时器的状态 JSON。",
        PropertyList({Property("hour", kPropertyTypeInteger, 0, 23),
                      Property("minute", kPropertyTypeInteger, 0, 59),
                      Property("repeat_daily", kPropertyTypeBoolean, true),
                      Property("label", kPropertyTypeString, "")}),
        [this](const PropertyList& p) -> ToolResult {
            int hour = p["hour"].value<int>();
            int minute = p["minute"].value<int>();
            bool daily = p["repeat_daily"].value<bool>();
            std::string label = p["label"].value<std::string>();
            if (AddAlarm(hour, minute, daily, label) == 0) {
                return std::unexpected("Too many timers, cancel one first");
            }
            return ToJson();
        });

    mcp.AddTool("self.timer.list",
                "查看当前所有计时器、倒计时和闹钟的状态与剩余时间。\n"
                "Use this when the user asks 还剩多久 / 我的闹钟几点 / 有哪些闹钟.",
                PropertyList(), [this](const PropertyList& p) -> ToolResult {
                    (void)p;
                    return ToJson();
                });

    mcp.AddTool("self.timer.cancel",
                "取消计时器或关掉正在响的闹钟。\n"
                "Args:\n"
                "  `id`: 计时器 id，取自 self.timer.list；传 0 表示全部取消\n"
                "Return: 取消后的状态 JSON。",
                PropertyList({Property("id", kPropertyTypeInteger, 0, 1000)}),
                [this](const PropertyList& p) -> ToolResult {
                    int id = p["id"].value<int>();
                    if (!Cancel(id)) {
                        return std::unexpected("No such timer: " + std::to_string(id));
                    }
                    return ToJson();
                });

    mcp.AddTool("self.timer.pause", "暂停正在运行的倒计时或秒表。\nArgs:\n  `id`: 计时器 id",
                PropertyList({Property("id", kPropertyTypeInteger, 0, 1000)}),
                [this](const PropertyList& p) -> ToolResult {
                    if (!Pause(p["id"].value<int>())) {
                        return std::unexpected("Timer is not running");
                    }
                    return ToJson();
                });

    mcp.AddTool("self.timer.resume", "继续已被暂停的计时器。\nArgs:\n  `id`: 计时器 id",
                PropertyList({Property("id", kPropertyTypeInteger, 0, 1000)}),
                [this](const PropertyList& p) -> ToolResult {
                    if (!Resume(p["id"].value<int>())) {
                        return std::unexpected("Timer is not paused");
                    }
                    return ToJson();
                });

    ESP_LOGI(TAG, "TimerManager initialized, %d restored alarm(s)", (int)entries_.size());
}

TimerEntry* TimerManager::Find(int id) {
    for (auto& entry : entries_) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

int TimerManager::AddCountdown(int64_t seconds, const std::string& label) {
    if (entries_.size() >= kMaxTimers) {
        return 0;
    }
    TimerEntry entry;
    entry.id = next_id_++;
    entry.kind = TimerKind::kCountdown;
    entry.state = TimerState::kRunning;
    entry.label = label;
    entry.duration_ms = seconds * 1000;
    entry.started_us = esp_timer_get_time();
    entries_.push_back(entry);
    ESP_LOGI(TAG, "countdown #%d for %lld s", entry.id, (long long)seconds);
    RefreshStatusBar();
    return entry.id;
}

int TimerManager::AddStopwatch(const std::string& label) {
    if (entries_.size() >= kMaxTimers) {
        return 0;
    }
    TimerEntry entry;
    entry.id = next_id_++;
    entry.kind = TimerKind::kStopwatch;
    entry.state = TimerState::kRunning;
    entry.label = label;
    entry.started_us = esp_timer_get_time();
    entries_.push_back(entry);
    ESP_LOGI(TAG, "stopwatch #%d started", entry.id);
    RefreshStatusBar();
    return entry.id;
}

int64_t TimerManager::ComputeNextFire(int hour, int minute) {
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    // 服务器时间未同步时系统年份是 1970，此时无法安排闹钟，
    // Tick 会在时间同步后自动补算。
    if (tm_now.tm_year < 2025 - 1900) {
        return 0;
    }
    struct tm target = tm_now;
    target.tm_hour = hour;
    target.tm_min = minute;
    target.tm_sec = 0;
    time_t fire = mktime(&target);
    if (fire == static_cast<time_t>(-1)) {
        return 0;
    }
    if (fire <= now) {
        fire += 24 * 60 * 60;
    }
    return static_cast<int64_t>(fire);
}

int TimerManager::AddAlarm(int hour, int minute, bool repeat_daily, const std::string& label) {
    if (entries_.size() >= kMaxTimers) {
        return 0;
    }
    TimerEntry entry;
    entry.id = next_id_++;
    entry.kind = TimerKind::kAlarm;
    entry.state = TimerState::kRunning;
    entry.label = label;
    entry.alarm_hour = hour;
    entry.alarm_minute = minute;
    entry.repeat_daily = repeat_daily;
    entry.next_fire_epoch = ComputeNextFire(hour, minute);
    entries_.push_back(entry);
    SaveAlarms();
    ESP_LOGI(TAG, "alarm #%d at %02d:%02d daily=%d", entry.id, hour, minute, (int)repeat_daily);
    return entry.id;
}

bool TimerManager::Cancel(int id) {
    if (id == 0) {
        CancelAll();
        return true;
    }
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->id != id) {
            continue;
        }
        bool was_alarm = it->kind == TimerKind::kAlarm;
        entries_.erase(it);
        if (was_alarm) {
            SaveAlarms();
        }
        // 让官方状态栏逻辑重新接管（恢复待机时间/状态文字），
        // 避免我们写死的倒计时残留在屏幕上。
        RefreshStatusBar();
        ESP_LOGI(TAG, "timer #%d cancelled", id);
        return true;
    }
    return false;
}

void TimerManager::CancelAll() {
    entries_.clear();
    SaveAlarms();
    RefreshStatusBar();
    ESP_LOGI(TAG, "all timers cancelled");
}

// 把状态栏交还给原有逻辑：先按当前剩余时间刷新一次，
// 若已经没有计时器，则触发官方 UpdateStatusBar 覆盖掉残留文字。
void TimerManager::RefreshStatusBar() {
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        return;
    }
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }
    std::string text;
    if (GetStatusText(text)) {
        display->SetStatus(text.c_str());
    } else {
        display->UpdateStatusBar(true);
    }
}

bool TimerManager::Pause(int id) {
    auto* entry = Find(id);
    if (entry == nullptr || entry->state != TimerState::kRunning ||
        entry->kind == TimerKind::kAlarm) {
        return false;
    }
    entry->accumulated_ms += (esp_timer_get_time() - entry->started_us) / 1000;
    entry->state = TimerState::kPaused;
    ESP_LOGI(TAG, "timer #%d paused at %lld ms", id, (long long)entry->accumulated_ms);
    return true;
}

bool TimerManager::Resume(int id) {
    auto* entry = Find(id);
    if (entry == nullptr || entry->state != TimerState::kPaused) {
        return false;
    }
    entry->started_us = esp_timer_get_time();
    entry->state = TimerState::kRunning;
    ESP_LOGI(TAG, "timer #%d resumed", id);
    return true;
}

void TimerManager::StartRinging(TimerEntry& entry) {
    entry.state = TimerState::kRinging;
    entry.ring_started_us = esp_timer_get_time();
    entry.last_beep_us = 0;
    entry.beep_count = 0;
    ESP_LOGW(TAG, "timer #%d ringing (%s)", entry.id, KindName(entry.kind));

    auto display = Board::GetInstance().GetDisplay();
    if (display != nullptr) {
        // 只用 ASCII 文案，避免内嵌 14px 字体缺字
        display->ShowNotification("TIME UP", 10000);
    }
}

void TimerManager::StopRinging(TimerEntry& entry) {
    if (entry.state == TimerState::kRinging) {
        entry.state = TimerState::kStopped;
    }
}

void TimerManager::Tick() {
    const int64_t now_us = esp_timer_get_time();
    bool need_save = false;

    for (auto it = entries_.begin(); it != entries_.end();) {
        TimerEntry& entry = *it;

        switch (entry.kind) {
            case TimerKind::kCountdown: {
                if (entry.state != TimerState::kRunning) {
                    break;
                }
                int64_t elapsed = entry.accumulated_ms + (now_us - entry.started_us) / 1000;
                if (elapsed >= entry.duration_ms) {
                    entry.accumulated_ms = entry.duration_ms;
                    StartRinging(entry);
                }
                break;
            }
            case TimerKind::kStopwatch:
                // 正计时只累加，不响铃
                break;
            case TimerKind::kAlarm: {
                if (entry.next_fire_epoch == 0) {
                    // 系统时间还没同步，每次 Tick 尝试补算
                    entry.next_fire_epoch = ComputeNextFire(entry.alarm_hour, entry.alarm_minute);
                    break;
                }
                if (entry.state == TimerState::kRunning &&
                    static_cast<int64_t>(time(nullptr)) >= entry.next_fire_epoch) {
                    StartRinging(entry);
                }
                break;
            }
        }

        // 响铃中：按节奏播放嵌入的闹钟语音，到时限或次数上限就收尾
        if (entry.state == TimerState::kRinging) {
            auto& app = Application::GetInstance();
            auto state = app.GetDeviceState();
            // 用户一旦发起交互（唤醒/聆听/说话），立即停铃并清掉已排队的铃声，
            // 否则铃声会压在对话上，听起来就是"打断不了"。
            bool interrupted = (state == kDeviceStateListening || state == kDeviceStateSpeaking ||
                                state == kDeviceStateConnecting);
            if (interrupted && entry.beep_count > 0) {
                app.GetAudioService().ResetDecoder();
                ESP_LOGI(TAG, "timer #%d ringing interrupted by user", entry.id);
                const bool was_alarm = entry.kind == TimerKind::kAlarm;
                const bool daily = entry.repeat_daily;
                StopRinging(entry);
                if (was_alarm && daily) {
                    entry.state = TimerState::kRunning;
                    entry.next_fire_epoch = ComputeNextFire(entry.alarm_hour, entry.alarm_minute);
                } else {
                    it = entries_.erase(it);
                    need_save = true;
                    continue;
                }
            } else if (!interrupted && entry.beep_count < kMaxBeeps &&
                       (entry.last_beep_us == 0 || now_us - entry.last_beep_us >= kBeepIntervalUs)) {
                app.GetAudioService().PlaySound(AlarmSound());
                entry.last_beep_us = now_us;
                entry.beep_count++;
                ESP_LOGI(TAG, "timer #%d beep %d", entry.id, entry.beep_count);
            }

            const bool timed_out = (now_us - entry.ring_started_us) >= kRingTimeoutUs;
            const bool enough = entry.beep_count >= kMaxBeeps;
            if (timed_out || enough) {
                const bool was_alarm = entry.kind == TimerKind::kAlarm;
                const bool daily = entry.repeat_daily;
                StopRinging(entry);
                if (was_alarm && daily) {
                    entry.state = TimerState::kRunning;
                    entry.next_fire_epoch = ComputeNextFire(entry.alarm_hour, entry.alarm_minute);
                    ESP_LOGI(TAG, "alarm #%d rescheduled for tomorrow", entry.id);
                } else {
                    it = entries_.erase(it);
                    need_save = true;
                    continue;
                }
            }
        }

        ++it;
    }

    if (need_save) {
        SaveAlarms();
    }

    // 每秒刷新一次状态栏
    if (now_us - last_display_update_us_ >= 1000LL * 1000) {
        last_display_update_us_ = now_us;
        UpdateStatusDisplay();
    }
}

bool TimerManager::GetStatusText(std::string& out) const {
    const int64_t now_us = esp_timer_get_time();

    // 响铃优先
    for (const auto& entry : entries_) {
        if (entry.state == TimerState::kRinging) {
            out = "TIME UP";
            return true;
        }
    }

    // 其次挑剩余时间最短的倒计时；只有在没有倒计时时才显示秒表
    const TimerEntry* best = nullptr;
    int64_t best_remaining = 0;
    for (const auto& entry : entries_) {
        if (entry.state != TimerState::kRunning && entry.state != TimerState::kPaused) {
            continue;
        }
        if (entry.kind != TimerKind::kCountdown) {
            continue;
        }
        int64_t elapsed = entry.accumulated_ms;
        if (entry.state == TimerState::kRunning) {
            elapsed += (now_us - entry.started_us) / 1000;
        }
        int64_t remaining = entry.duration_ms - elapsed;
        if (best == nullptr || remaining < best_remaining) {
            best = &entry;
            best_remaining = remaining;
        }
    }

    // 没有倒计时时退回显示秒表
    if (best == nullptr) {
        for (const auto& entry : entries_) {
            if (entry.state != TimerState::kRunning && entry.state != TimerState::kPaused) {
                continue;
            }
            if (entry.kind != TimerKind::kStopwatch) {
                continue;
            }
            int64_t elapsed = entry.accumulated_ms;
            if (entry.state == TimerState::kRunning) {
                elapsed += (now_us - entry.started_us) / 1000;
            }
            if (best == nullptr || elapsed > -best_remaining) {
                best = &entry;
                best_remaining = -elapsed;
            }
        }
    }
    if (best == nullptr) {
        return false;
    }

    int64_t ms = best_remaining < 0 ? -best_remaining : best_remaining;
    int64_t total_sec = ms / 1000;
    int hours = static_cast<int>(total_sec / 3600);
    int minutes = static_cast<int>((total_sec % 3600) / 60);
    int seconds = static_cast<int>(total_sec % 60);

    char buf[24];
    const char* mark = best->state == TimerState::kPaused ? "||" : "";
    if (hours > 0) {
        snprintf(buf, sizeof(buf), "%s%d:%02d:%02d", mark, hours, minutes, seconds);
    } else {
        snprintf(buf, sizeof(buf), "%s%02d:%02d", mark, minutes, seconds);
    }
    out = buf;
    return true;
}

void TimerManager::UpdateStatusDisplay() {
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        return;
    }
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }

    std::string text;
    if (!GetStatusText(text)) {
        // 没有计时器：把状态栏交还官方逻辑，由它显示 HH:MM
        if (status_owned_by_timer_) {
            status_owned_by_timer_ = false;
            display->UpdateStatusBar(true);
        }
        return;
    }

    // 时钟 HH:MM 和倒计时共用 status_label_，必须合并成一行，
    // 否则会互相顶掉。格式： "12:34  05:23"
    char clock[8] = "";
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    if (tm_now.tm_year >= 2025 - 1900) {
        snprintf(clock, sizeof(clock), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    }

    std::string line;
    if (clock[0] != '\0') {
        line = std::string(clock) + "  " + text;
    } else {
        line = text;
    }
    status_owned_by_timer_ = true;
    display->SetStatus(line.c_str());
}

std::string TimerManager::ToJson() const {
    const int64_t now_us = esp_timer_get_time();
    CJsonUniquePtr root(cJSON_CreateObject());
    CJsonUniquePtr array(cJSON_CreateArray());
    if (root == nullptr || array == nullptr) {
        return "{}";
    }

    for (const auto& entry : entries_) {
        CJsonUniquePtr item(cJSON_CreateObject());
        if (item == nullptr) {
            continue;
        }
        cJSON_AddNumberToObject(item.get(), "id", entry.id);
        cJSON_AddStringToObject(item.get(), "kind", KindName(entry.kind));
        cJSON_AddStringToObject(item.get(), "state", StateName(entry.state));
        cJSON_AddStringToObject(item.get(), "label", entry.label.c_str());

        if (entry.kind == TimerKind::kAlarm) {
            char at[8];
            snprintf(at, sizeof(at), "%02d:%02d", entry.alarm_hour, entry.alarm_minute);
            cJSON_AddStringToObject(item.get(), "time", at);
            cJSON_AddBoolToObject(item.get(), "repeat_daily", entry.repeat_daily);
        } else {
            int64_t elapsed = entry.accumulated_ms;
            if (entry.state == TimerState::kRunning) {
                elapsed += (now_us - entry.started_us) / 1000;
            }
            int64_t remaining = entry.kind == TimerKind::kStopwatch ? 0 : entry.duration_ms - elapsed;
            if (remaining < 0) {
                remaining = 0;
            }
            cJSON_AddNumberToObject(item.get(), "remaining_seconds", remaining / 1000);
            cJSON_AddNumberToObject(item.get(), "elapsed_seconds", elapsed / 1000);
        }

        cJSON_AddItemToArray(array.get(), item.get());
        item.release();
    }

    cJSON_AddItemToObject(root.get(), "timers", array.get());
    array.release();

    CJsonStringUniquePtr str(cJSON_PrintUnformatted(root.get()));
    return str != nullptr ? std::string(str.get()) : "{}";
}

void TimerManager::SaveAlarms() {
    std::string json = "[";
    bool first = true;
    for (const auto& entry : entries_) {
        if (entry.kind != TimerKind::kAlarm) {
            continue;
        }
        if (!first) {
            json += ",";
        }
        first = false;
        char buf[224];
        snprintf(buf, sizeof(buf), "{\"h\":%d,\"m\":%d,\"d\":%s,\"l\":\"%s\"}", entry.alarm_hour,
                 entry.alarm_minute, entry.repeat_daily ? "true" : "false", entry.label.c_str());
        json += buf;
    }
    json += "]";

    Settings settings("timer", true);
    settings.SetString("alarms", json);
}

void TimerManager::LoadAlarms() {
    Settings settings("timer", false);
    std::string json = settings.GetString("alarms", "");
    if (json.empty()) {
        return;
    }

    cJSON* root = cJSON_Parse(json.c_str());
    if (root == nullptr) {
        ESP_LOGW(TAG, "Failed to parse stored alarms");
        return;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root) {
        auto h = cJSON_GetObjectItem(item, "h");
        auto m = cJSON_GetObjectItem(item, "m");
        if (!cJSON_IsNumber(h) || !cJSON_IsNumber(m)) {
            continue;
        }
        auto d = cJSON_GetObjectItem(item, "d");
        auto l = cJSON_GetObjectItem(item, "l");

        TimerEntry entry;
        entry.id = next_id_++;
        entry.kind = TimerKind::kAlarm;
        entry.state = TimerState::kRunning;
        entry.label = cJSON_IsString(l) ? l->valuestring : "";
        entry.alarm_hour = h->valueint;
        entry.alarm_minute = m->valueint;
        entry.repeat_daily = cJSON_IsBool(d) ? cJSON_IsTrue(d) : true;
        entry.next_fire_epoch = ComputeNextFire(entry.alarm_hour, entry.alarm_minute);
        entries_.push_back(entry);
        ESP_LOGI(TAG, "restored alarm %02d:%02d", entry.alarm_hour, entry.alarm_minute);
    }
    cJSON_Delete(root);
}
