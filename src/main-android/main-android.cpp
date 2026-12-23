/*!
 * @file main-android.cpp
 * @brief Android 向けネイティブ端末フロントエンドおよび JNI ブリッジ実装
 */

#include "main-android/main-android.h"
#include "core/asking-player.h"
#include "core/game-play.h"
#include "game-option/runtime-arguments.h"
#include "io/files-util.h"
#include "locale/character-encoding.h"
#include "locale/multibyte-char.h"
#include "main/angband-initializer.h"
#include "player/process-name.h"
#include "system/angband.h"
#include "system/player-type-definition.h"
#include "system/system-variables.h"
#include "term/gameterm.h"
#include "term/term-color-types.h"
#include "term/z-term.h"
#include "term/z-util.h"
#include "util/angband-files.h"
#include "util/int-char-converter.h"
#include "util/string-processor.h"

#include <android/log.h>
#include <jni.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr const char *LOG_TAG = "HengbandNative";

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

constexpr int ANDROID_KEY_QUEUE_SIZE = 1024;
constexpr size_t GAME_THREAD_STACK_SIZE = 8 * 1024 * 1024;

struct AndroidQuitException : public std::exception {
    std::string message;
    explicit AndroidQuitException(std::string msg)
        : message(std::move(msg))
    {
    }
    const char *what() const noexcept override
    {
        return message.c_str();
    }
};

struct TermSnapshot {
    int cols = TERM_DEFAULT_COLS;
    int rows = TERM_DEFAULT_ROWS;
    int cursor_x = 0;
    int cursor_y = 0;
    bool cursor_visible = false;
    uint64_t revision = 0;
    std::vector<int32_t> cells;
    std::vector<int32_t> colors;
};

struct ResizeRequest {
    bool pending = false;
    int cols = TERM_DEFAULT_COLS;
    int rows = TERM_DEFAULT_ROWS;
};

struct GameLaunchArgs {
    std::string lib_path;
    std::string player_name;
    bool new_game = false;
    int initial_cols = TERM_DEFAULT_COLS;
    int initial_rows = TERM_DEFAULT_ROWS;
};

struct AndroidFrontendState {
    JavaVM *jvm = nullptr;
    jobject callback_global = nullptr;
    jmethodID on_frame_updated_mid = nullptr;
    jmethodID on_game_ended_mid = nullptr;
    jmethodID on_game_log_mid = nullptr;

    std::atomic<int> game_state{ static_cast<int>(hengband_android::GameState::IDLE) };
    std::atomic<bool> shutdown_requested{ false };

    pthread_t game_thread{};
    bool game_thread_started = false;

    std::array<term_type, hengband_android::ANDROID_TERM_COUNT> terms;

    std::mutex snapshot_mutex;
    std::array<TermSnapshot, hengband_android::ANDROID_TERM_COUNT> snapshots;

    std::mutex input_mutex;
    std::condition_variable input_cv;
    std::deque<char> input_queue;
    std::array<ResizeRequest, hengband_android::ANDROID_TERM_COUNT> resize_requests;
};

AndroidFrontendState g_state;

int32_t decode_utf8_codepoint(std::string_view sv)
{
    if (sv.empty()) {
        return ' ';
    }

    const auto b0 = static_cast<unsigned char>(sv[0]);
    if (b0 < 0x80) {
        return static_cast<int32_t>(b0);
    }

    if ((b0 & 0xE0) == 0xC0 && sv.size() >= 2) {
        return ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(sv[1]) & 0x3F);
    }

    if ((b0 & 0xF0) == 0xE0 && sv.size() >= 3) {
        return ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(sv[1]) & 0x3F) << 6) | (static_cast<unsigned char>(sv[2]) & 0x3F);
    }

    if ((b0 & 0xF8) == 0xF0 && sv.size() >= 4) {
        return ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(sv[1]) & 0x3F) << 12) | ((static_cast<unsigned char>(sv[2]) & 0x3F) << 6) | (static_cast<unsigned char>(sv[3]) & 0x3F);
    }

    return '?';
}

int32_t attr_to_argb(TERM_COLOR attr)
{
    const auto idx = static_cast<uint8_t>(attr & 0x0F);
    const auto r = static_cast<int32_t>(angband_color_table[idx][1]);
    const auto g = static_cast<int32_t>(angband_color_table[idx][2]);
    const auto b = static_cast<int32_t>(angband_color_table[idx][3]);
    return static_cast<int32_t>(0xFF000000U | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b));
}

JNIEnv *get_jni_env(bool &attached_here)
{
    attached_here = false;
    if (g_state.jvm == nullptr) {
        return nullptr;
    }

    JNIEnv *env = nullptr;
    const auto res = g_state.jvm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (res == JNI_OK) {
        return env;
    }

    if (res == JNI_EDETACHED) {
        JavaVMAttachArgs args{ JNI_VERSION_1_6, "HengbandGameThread", nullptr };
        if (g_state.jvm->AttachCurrentThread(&env, &args) == JNI_OK) {
            attached_here = true;
            return env;
        }
    }

    return nullptr;
}

void notify_frame_updated(int term_index)
{
    if (g_state.callback_global == nullptr || g_state.on_frame_updated_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    env->CallVoidMethod(g_state.callback_global, g_state.on_frame_updated_mid, static_cast<jint>(term_index));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

void notify_game_log(std::string_view message)
{
    if (g_state.callback_global == nullptr || g_state.on_game_log_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    const std::string msg_str(message);
    jstring jmsg = env->NewStringUTF(msg_str.c_str());
    if (jmsg != nullptr) {
        env->CallVoidMethod(g_state.callback_global, g_state.on_game_log_mid, jmsg);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(jmsg);
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

void notify_game_ended(std::string_view message)
{
    if (g_state.callback_global == nullptr || g_state.on_game_ended_mid == nullptr) {
        return;
    }

    bool attached = false;
    JNIEnv *env = get_jni_env(attached);
    if (env == nullptr) {
        return;
    }

    const std::string msg_str(message);
    jstring jmsg = env->NewStringUTF(msg_str.c_str());
    if (jmsg != nullptr) {
        env->CallVoidMethod(g_state.callback_global, g_state.on_game_ended_mid, jmsg);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(jmsg);
    }

    if (attached) {
        g_state.jvm->DetachCurrentThread();
    }
}

int find_term_index(const term_type *t)
{
    for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
        if (&g_state.terms[i] == t) {
            return i;
        }
    }
    return 0;
}

void publish_term_snapshot(term_type *t)
{
    if (t == nullptr || t->scr == nullptr) {
        return;
    }

    const int index = find_term_index(t);
    const int cols = static_cast<int>(t->wid);
    const int rows = static_cast<int>(t->hgt);
    const auto &scr = *t->scr;

    {
        std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
        auto &snap = g_state.snapshots[index];
        snap.cols = cols;
        snap.rows = rows;
        snap.cursor_x = static_cast<int>(scr.cx);
        snap.cursor_y = static_cast<int>(scr.cy);
        snap.cursor_visible = scr.cv && !scr.cu;

        const size_t total = static_cast<size_t>(cols) * static_cast<size_t>(rows);
        snap.cells.resize(total);
        snap.colors.resize(total);

        for (int y = 0; y < rows; ++y) {
            const auto &row_a = scr.a[y];
            const auto &row_c = scr.c[y];
            const size_t row_offset = static_cast<size_t>(y) * static_cast<size_t>(cols);
            for (int x = 0; x < cols; ++x) {
                const auto &ch = row_c[x];
                const auto attr = row_a[x];
                const int32_t argb = attr_to_argb(attr);
                snap.colors[row_offset + x] = argb;

                if (ch.is_wide_trail()) {
                    snap.cells[row_offset + x] = hengband_android::CELL_WIDE_TRAIL;
                } else if (ch.is_wide_lead()) {
                    const int32_t cp = decode_utf8_codepoint(ch.view());
                    snap.cells[row_offset + x] = cp | hengband_android::CELL_WIDE_FLAG;
                } else {
                    const int32_t cp = decode_utf8_codepoint(ch.view());
                    snap.cells[row_offset + x] = (cp <= 0) ? ' ' : cp;
                }
            }
        }

        ++snap.revision;
    }

    notify_frame_updated(index);
}

void apply_pending_resizes()
{
    std::array<ResizeRequest, hengband_android::ANDROID_TERM_COUNT> pending;
    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
            if (g_state.resize_requests[i].pending) {
                pending[i] = g_state.resize_requests[i];
                g_state.resize_requests[i].pending = false;
            }
        }
    }

    auto *old_term = game_term;
    for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
        if (!pending[i].pending) {
            continue;
        }

        const TermSize size{ pending[i].cols, pending[i].rows };
        if (!is_valid_term_size(i, size)) {
            continue;
        }

        auto *t = angband_terms[i];
        if (t == nullptr) {
            continue;
        }

        if (t->wid != size.cols || t->hgt != size.rows) {
            term_activate(t);
            term_resize(size.cols, size.rows);
            publish_term_snapshot(t);
        }
    }

    if (old_term != nullptr) {
        term_activate(old_term);
    }
}

bool drain_one_key_to_term()
{
    std::string batch;
    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        if (g_state.input_queue.empty()) {
            return false;
        }

        const int room = term_key_queue_room();
        if (room <= 0) {
            return false;
        }

        // 1文字または連続入力をまとめて移す（順序を保持するため term_keys_append を使用）
        const size_t count = std::min<size_t>(g_state.input_queue.size(), static_cast<size_t>(room));
        batch.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            batch.push_back(g_state.input_queue.front());
            g_state.input_queue.pop_front();
        }
    }

    if (!batch.empty()) {
        (void)term_keys_append(batch);
        return true;
    }

    return false;
}

errr android_term_xtra(int n, int v)
{
    switch (n) {
    case TERM_XTRA_CLEAR:
    case TERM_XTRA_FRESH:
        publish_term_snapshot(game_term);
        return 0;

    case TERM_XTRA_REACT:
        for (int i = 0; i < hengband_android::ANDROID_TERM_COUNT; ++i) {
            if (angband_terms[i] != nullptr) {
                publish_term_snapshot(angband_terms[i]);
            }
        }
        return 0;

    case TERM_XTRA_FLUSH: {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        g_state.input_queue.clear();
        return 0;
    }

    case TERM_XTRA_DELAY:
        if (v > 0) {
            publish_term_snapshot(game_term);
            std::this_thread::sleep_for(std::chrono::milliseconds(v));
        }
        return 0;

    case TERM_XTRA_EVENT: {
        if (g_state.shutdown_requested.load()) {
            throw AndroidQuitException("shutdown");
        }

        apply_pending_resizes();

        if (v == 0) {
            return drain_one_key_to_term() ? 0 : 1;
        }

        // ブロッキング入力待ちに入る前に最新画面を必ず UI へ反映
        publish_term_snapshot(game_term);

        while (true) {
            if (g_state.shutdown_requested.load()) {
                throw AndroidQuitException("shutdown");
            }

            apply_pending_resizes();

            if (drain_one_key_to_term()) {
                return 0;
            }

            std::unique_lock<std::mutex> lock(g_state.input_mutex);
            g_state.input_cv.wait(lock, [] {
                if (g_state.shutdown_requested.load() || !g_state.input_queue.empty()) {
                    return true;
                }
                for (const auto &req : g_state.resize_requests) {
                    if (req.pending) {
                        return true;
                    }
                }
                return false;
            });
        }
    }

    default:
        return 0;
    }
}

void android_plog(std::string_view str)
{
    if (str.empty()) {
        return;
    }

    const auto converted = sys_to_utf8(str);
    const auto msg = converted.value_or(std::string(str));
    LOGW("plog: %s", msg.c_str());
    notify_game_log(msg);
}

void android_quit(std::string_view str)
{
    const auto converted = sys_to_utf8(str);
    const auto msg = converted.value_or(std::string(str));
    LOGI("quit requested: %s", msg.c_str());
    throw AndroidQuitException(msg);
}

void init_android_terms(int main_cols, int main_rows)
{
    const int cols = std::clamp(main_cols, MAIN_TERM_MIN_COLS, TERM_MAX_COLS);
    const int rows = std::clamp(main_rows, MAIN_TERM_MIN_ROWS, TERM_MAX_ROWS);

    ANGBAND_SYS = "android";
    plog_aux = android_plog;
    quit_aux = android_quit;
    core_aux = android_quit;

    for (int i = hengband_android::ANDROID_TERM_COUNT - 1; i >= 0; --i) {
        auto *t = &g_state.terms[i];
        const int w = (i == 0) ? cols : TERM_DEFAULT_COLS;
        const int h = (i == 0) ? rows : TERM_DEFAULT_ROWS;

        term_init(t, w, h, ANDROID_KEY_QUEUE_SIZE);
        t->soft_cursor = true;
        t->never_bored = true;
        t->never_frosh = true;
        t->attr_blank = TERM_WHITE;
        t->char_blank = ' ';
        t->xtra_hook = android_term_xtra;

        term_activate(t);
        angband_terms[i] = t;
        publish_term_snapshot(t);
    }

    term_screen = &g_state.terms[0];
}

void nuke_android_terms()
{
    for (auto it = angband_terms.rbegin(); it != angband_terms.rend(); ++it) {
        auto *term = *it;
        if (term != nullptr) {
            term_nuke(term);
            *it = nullptr;
        }
    }
    term_screen = nullptr;
}

void *game_thread_entry(void *raw_args)
{
    std::unique_ptr<GameLaunchArgs> args(static_cast<GameLaunchArgs *>(raw_args));
    bool attached_to_jvm = false;
    if (g_state.jvm != nullptr) {
        JNIEnv *env = nullptr;
        JavaVMAttachArgs attach_args{ JNI_VERSION_1_6, "HengbandGameThread", nullptr };
        if (g_state.jvm->AttachCurrentThread(&env, &attach_args) == JNI_OK) {
            attached_to_jvm = true;
        }
    }

    auto lib_path = std::move(args->lib_path);
    const auto player_name = std::move(args->player_name);
    const bool new_game = args->new_game;
    const int initial_cols = args->initial_cols;
    const int initial_rows = args->initial_rows;

    LOGI("Starting Hengband game thread. lib=%s, player=%s, new_game=%d, size=%dx%d",
        lib_path.c_str(), player_name.c_str(), new_game ? 1 : 0, initial_cols, initial_rows);

    g_state.game_state.store(static_cast<int>(hengband_android::GameState::STARTING));
    std::string end_message;

    try {
        program_name = "hengband-android";

        if (!lib_path.empty() && lib_path.back() != '/') {
            lib_path.push_back('/');
        }
        init_file_paths(lib_path);

        // 必要な書き込みディレクトリを念のため作成
        std::error_code ec;
        std::filesystem::create_directories(ANGBAND_DIR_APEX, ec);
        std::filesystem::create_directories(ANGBAND_DIR_BONE, ec);
        std::filesystem::create_directories(ANGBAND_DIR_DATA, ec);
        std::filesystem::create_directories(ANGBAND_DIR_SAVE, ec);
        std::filesystem::create_directories(ANGBAND_DIR_USER, ec);

        if (!player_name.empty()) {
            auto normalized = player_name;
#ifdef JP
            normalize_to_ms_characters(normalized);
#endif
            angband_strcpy(p_ptr->name, str_prefix_by_width(normalized, PLAYER_NAME_MAX_WIDTH), sizeof(p_ptr->name));
        } else {
            angband_strcpy(p_ptr->name, "PLAYER", sizeof(p_ptr->name));
        }

        process_player_name(p_ptr, true);
        init_android_terms(initial_cols, initial_rows);

        g_state.game_state.store(static_cast<int>(hengband_android::GameState::RUNNING));

        {
            TermCenteredOffsetSetter tcos(MAIN_TERM_MIN_COLS, MAIN_TERM_MIN_ROWS);
            init_angband(p_ptr, false);
            pause_line(MAIN_TERM_MIN_ROWS - 1);
        }

        play_game(p_ptr, new_game, false);
    } catch (const AndroidQuitException &e) {
        end_message = e.message;
        LOGI("Hengband exited via quit(): %s", end_message.c_str());
    } catch (const std::exception &e) {
        end_message = std::string("Exception: ") + e.what();
        LOGE("Hengband crashed with std::exception: %s", e.what());
    } catch (...) {
        end_message = "Unknown native exception";
        LOGE("Hengband crashed with unknown exception");
    }

    nuke_android_terms();
    g_state.game_state.store(static_cast<int>(hengband_android::GameState::ENDED));
    notify_game_ended(end_message);

    if (attached_to_jvm && g_state.jvm != nullptr) {
        g_state.jvm->DetachCurrentThread();
    }
    return nullptr;
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void * /*reserved*/)
{
    g_state.jvm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeStartGame(
    JNIEnv *env, jclass /*clazz*/, jstring jLibPath, jstring jPlayerName, jboolean jNewGame,
    jint jCols, jint jRows, jobject jCallback)
{
    const auto state = static_cast<hengband_android::GameState>(g_state.game_state.load());
    if (state == hengband_android::GameState::STARTING || state == hengband_android::GameState::RUNNING) {
        LOGW("nativeStartGame called while game is already running");
        return JNI_FALSE;
    }

    if (g_state.game_thread_started) {
        pthread_join(g_state.game_thread, nullptr);
        g_state.game_thread_started = false;
    }

    if (g_state.callback_global != nullptr) {
        env->DeleteGlobalRef(g_state.callback_global);
        g_state.callback_global = nullptr;
    }

    if (jCallback != nullptr) {
        g_state.callback_global = env->NewGlobalRef(jCallback);
        jclass cbClass = env->GetObjectClass(jCallback);
        g_state.on_frame_updated_mid = env->GetMethodID(cbClass, "onFrameUpdated", "(I)V");
        g_state.on_game_ended_mid = env->GetMethodID(cbClass, "onGameEnded", "(Ljava/lang/String;)V");
        g_state.on_game_log_mid = env->GetMethodID(cbClass, "onGameLog", "(Ljava/lang/String;)V");
        env->DeleteLocalRef(cbClass);
    }

    std::string lib_path;
    if (jLibPath != nullptr) {
        const char *utf = env->GetStringUTFChars(jLibPath, nullptr);
        if (utf != nullptr) {
            lib_path = utf;
            env->ReleaseStringUTFChars(jLibPath, utf);
        }
    }

    std::string player_name;
    if (jPlayerName != nullptr) {
        const char *utf = env->GetStringUTFChars(jPlayerName, nullptr);
        if (utf != nullptr) {
            player_name = utf;
            env->ReleaseStringUTFChars(jPlayerName, utf);
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        g_state.input_queue.clear();
        for (auto &req : g_state.resize_requests) {
            req.pending = false;
        }
    }
    g_state.shutdown_requested.store(false);

    auto launch_args = std::make_unique<GameLaunchArgs>(GameLaunchArgs{
        std::move(lib_path),
        std::move(player_name),
        jNewGame == JNI_TRUE,
        static_cast<int>(jCols),
        static_cast<int>(jRows),
    });

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, GAME_THREAD_STACK_SIZE);
    const int rc = pthread_create(&g_state.game_thread, &attr, game_thread_entry, launch_args.get());
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        LOGE("pthread_create failed with error %d", rc);
        return JNI_FALSE;
    }

    launch_args.release();
    g_state.game_thread_started = true;
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativePushKey(
    JNIEnv * /*env*/, jclass /*clazz*/, jint keyCode)
{
    if (keyCode == 0) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        g_state.input_queue.push_back(static_cast<char>(keyCode & 0xFF));
    }
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativePushText(
    JNIEnv *env, jclass /*clazz*/, jstring jText)
{
    if (jText == nullptr) {
        return;
    }

    const char *utf = env->GetStringUTFChars(jText, nullptr);
    if (utf == nullptr) {
        return;
    }

    std::string text(utf);
    env->ReleaseStringUTFChars(jText, utf);

    if (text.empty()) {
        return;
    }

#ifdef JP
    normalize_to_ms_characters(text);
#endif

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        for (const char ch : text) {
            if (ch != '\0') {
                g_state.input_queue.push_back(ch);
            }
        }
    }
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeRequestResize(
    JNIEnv * /*env*/, jclass /*clazz*/, jint termIndex, jint cols, jint rows)
{
    if (termIndex < 0 || termIndex >= hengband_android::ANDROID_TERM_COUNT) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_state.input_mutex);
        auto &req = g_state.resize_requests[termIndex];
        req.cols = static_cast<int>(cols);
        req.rows = static_cast<int>(rows);
        req.pending = true;
    }
    g_state.input_cv.notify_all();
}

JNIEXPORT void JNICALL Java_org_hengband_android_NativeBridge_nativeRequestShutdown(
    JNIEnv * /*env*/, jclass /*clazz*/)
{
    g_state.shutdown_requested.store(true);
    g_state.input_cv.notify_all();
}

JNIEXPORT jint JNICALL Java_org_hengband_android_NativeBridge_nativeGetState(
    JNIEnv * /*env*/, jclass /*clazz*/)
{
    return static_cast<jint>(g_state.game_state.load());
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeGetTermInfo(
    JNIEnv *env, jclass /*clazz*/, jint termIndex, jintArray jOutInfo)
{
    if (termIndex < 0 || termIndex >= hengband_android::ANDROID_TERM_COUNT || jOutInfo == nullptr) {
        return JNI_FALSE;
    }

    if (env->GetArrayLength(jOutInfo) < 7) {
        return JNI_FALSE;
    }

    jint info[7]{};
    {
        std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
        const auto &snap = g_state.snapshots[termIndex];
        info[0] = static_cast<jint>(snap.cols);
        info[1] = static_cast<jint>(snap.rows);
        info[2] = static_cast<jint>(snap.cursor_x);
        info[3] = static_cast<jint>(snap.cursor_y);
        info[4] = snap.cursor_visible ? 1 : 0;
        info[5] = static_cast<jint>(snap.revision & 0xFFFFFFFFULL);
        info[6] = static_cast<jint>((snap.revision >> 32) & 0xFFFFFFFFULL);
    }

    env->SetIntArrayRegion(jOutInfo, 0, 7, info);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL Java_org_hengband_android_NativeBridge_nativeCopyTermBuffer(
    JNIEnv *env, jclass /*clazz*/, jint termIndex, jintArray jOutCells, jintArray jOutColors)
{
    if (termIndex < 0 || termIndex >= hengband_android::ANDROID_TERM_COUNT || jOutCells == nullptr || jOutColors == nullptr) {
        return JNI_FALSE;
    }

    std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
    const auto &snap = g_state.snapshots[termIndex];
    const jsize needed = static_cast<jsize>(snap.cells.size());
    if (needed <= 0) {
        return JNI_FALSE;
    }

    if (env->GetArrayLength(jOutCells) < needed || env->GetArrayLength(jOutColors) < needed) {
        return JNI_FALSE;
    }

    static_assert(sizeof(jint) == sizeof(int32_t));
    env->SetIntArrayRegion(jOutCells, 0, needed, reinterpret_cast<const jint *>(snap.cells.data()));
    env->SetIntArrayRegion(jOutColors, 0, needed, reinterpret_cast<const jint *>(snap.colors.data()));
    return JNI_TRUE;
}

} // extern "C"
