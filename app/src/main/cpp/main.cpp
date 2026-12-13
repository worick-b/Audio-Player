#include <jni.h>
#include <GLES3/gl3.h>
#include <mutex>
#include "nanovg.h"
#include "PlayerUI.hpp"

namespace {

enum class TouchAction : jint {
    Down = 0,
    Up   = 1,
    Move = 2
};

struct EngineState {
    NVGcontext* vg = nullptr;
    KTUI::Context ui{};
    WorickBPlayer::PlayerApp app{};
    std::mutex appMutex{};
    JavaVM* jvm = nullptr;
    jobject activityObj = nullptr;
    jmethodID midRequestRender = nullptr;
    jmethodID midRasterGlyph = nullptr;
    jmethodID midIgnoreFocus = nullptr;
    jmethodID midSyncNotif = nullptr;
    jmethodID midHasPerm = nullptr;
    jmethodID midOpenPerm = nullptr;
    jmethodID midOpenUrl = nullptr;
    jmethodID midCheckUpdate = nullptr;
    int width = 0;
    int height = 0;
};

EngineState g_eng{};

template <typename Fn>
void WithJNIEnv(Fn&& fn) {
    if (!g_eng.jvm || !g_eng.activityObj) return;
    JNIEnv* env = nullptr;
    bool attached = false;
    void* rawEnv = nullptr;

    if (g_eng.jvm->GetEnv(&rawEnv, JNI_VERSION_1_6) != JNI_OK) {
        if (g_eng.jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    } else {
        env = static_cast<JNIEnv*>(rawEnv);
    }

    if (env) {
        fn(env);
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (attached) g_eng.jvm->DetachCurrentThread();
}

void CallVoidStringMethodJNI(jmethodID mid, const std::string& str) {
    if (!mid) return;
    WithJNIEnv([&](JNIEnv* env) {
        jstring jStr = env->NewStringUTF(str.c_str());
        if (jStr) {
            env->CallVoidMethod(g_eng.activityObj, mid, jStr);
            env->DeleteLocalRef(jStr);
        }
    });
}

void OnRequestRedrawJNI() {
    if (g_eng.midRequestRender) {
        WithJNIEnv([](JNIEnv* env) {
            env->CallVoidMethod(g_eng.activityObj, g_eng.midRequestRender);
        });
    }
}

void SyncNotificationJNI() {
    if (!g_eng.midSyncNotif || !g_eng.app.engine.hasTrack.load()) return;
    auto meta = g_eng.app.engine.GetMetadataSnapshot();
    bool playing = g_eng.app.engine.isPlaying.load();
    jlong posMs = static_cast<jlong>(g_eng.app.engine.positionSec.load() * 1000.0);
    jlong durMs = static_cast<jlong>(g_eng.app.engine.durationSec.load() * 1000.0);
    jfloat speed = g_eng.app.engine.playbackSpeed.load();
    jint repMode = 0;
    {
        std::lock_guard<std::mutex> lock(g_eng.appMutex);
        repMode = static_cast<jint>(g_eng.app.repeatMode);
    }

    WithJNIEnv([&](JNIEnv* env) {
        jstring jTitle = env->NewStringUTF(meta.title.c_str());
        jstring jArtist = env->NewStringUTF(meta.artist.c_str());
        if (jTitle && jArtist) {
            env->CallVoidMethod(g_eng.activityObj, g_eng.midSyncNotif, jTitle, jArtist,
                                static_cast<jboolean>(playing), posMs, durMs, speed, repMode);
        }
        if (jArtist) env->DeleteLocalRef(jArtist);
        if (jTitle) env->DeleteLocalRef(jTitle);
    });
    OnRequestRedrawJNI();
}

bool CheckStoragePermJNI() {
    bool ok = true;
    if (g_eng.midHasPerm) {
        WithJNIEnv([&](JNIEnv* env) {
            ok = (env->CallBooleanMethod(g_eng.activityObj, g_eng.midHasPerm) == JNI_TRUE);
        });
    }
    return ok;
}

void OpenStoragePermJNI() {
    if (g_eng.midOpenPerm) {
        WithJNIEnv([](JNIEnv* env) {
            env->CallVoidMethod(g_eng.activityObj, g_eng.midOpenPerm);
        });
    }
}

void SavePlayerConfig() {
    if (g_eng.app.configFilePath.empty()) return;
    g_eng.ui.SetConfigStr("last_dir", g_eng.app.currentDir.string());
    g_eng.ui.SetConfigStr("ignore_focus", g_eng.app.ignoreAudioFocus ? "1" : "0");
    std::string joinedFavs;
    for (size_t i = 0; i < g_eng.app.bookmarks.size(); ++i) {
        if (i > 0) joinedFavs.push_back('|');
        joinedFavs += g_eng.app.bookmarks.at(i);
    }
    g_eng.ui.SetConfigStr("bookmarks", joinedFavs);
    g_eng.ui.SaveConfig(g_eng.app.configFilePath);
}

void ReleaseNativeResources(JNIEnv* env) {
    if (g_eng.vg) {
        nvgDeleteGLES3(g_eng.vg);
        g_eng.vg = nullptr;
    }
    if (env && g_eng.activityObj) {
        env->DeleteGlobalRef(g_eng.activityObj);
        g_eng.activityObj = nullptr;
    }
    g_eng.midRequestRender = nullptr;
    g_eng.midRasterGlyph = nullptr;
    g_eng.midIgnoreFocus = nullptr;
    g_eng.midSyncNotif = nullptr;
    g_eng.midHasPerm = nullptr;
    g_eng.midOpenPerm = nullptr;
    g_eng.midOpenUrl = nullptr;
    g_eng.midCheckUpdate = nullptr;
}

} // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_MainActivity_nativeInit(JNIEnv* env, jobject thiz, jfloat density, jstring jCfgPath) {
    if (!env || !thiz) return;
    ReleaseNativeResources(env);

    env->GetJavaVM(&g_eng.jvm);
    g_eng.activityObj = env->NewGlobalRef(thiz);

    if (jCfgPath) {
        if (const char* utf = env->GetStringUTFChars(jCfgPath, nullptr)) {
            g_eng.app.configFilePath = utf;
            env->ReleaseStringUTFChars(jCfgPath, utf);
        }
    }

    if (jclass cls = env->GetObjectClass(thiz)) {
        std::string sigRaster = "(II)";
        sigRaster.push_back(static_cast<char>(91));
        sigRaster.push_back('B');
        g_eng.midRequestRender = env->GetMethodID(cls, "requestRenderFromNative", "()V");
        g_eng.midRasterGlyph   = env->GetMethodID(cls, "renderGlyphRgbaFromNative", sigRaster.c_str());
        g_eng.midIgnoreFocus   = env->GetMethodID(cls, "setIgnoreAudioFocusNative", "(Z)V");
        g_eng.midSyncNotif     = env->GetMethodID(cls, "syncMediaNotification", "(Ljava/lang/String;Ljava/lang/String;ZJJFI)V");
        g_eng.midHasPerm       = env->GetMethodID(cls, "hasStoragePermission", "()Z");
        g_eng.midOpenPerm      = env->GetMethodID(cls, "openStoragePermission", "()V");
        g_eng.midOpenUrl       = env->GetMethodID(cls, "openUrl", "(Ljava/lang/String;)V");
        g_eng.midCheckUpdate   = env->GetMethodID(cls, "checkGitHubUpdate", "(Ljava/lang/String;)V");
        env->DeleteLocalRef(cls);
        if (env->ExceptionCheck()) env->ExceptionClear();
    }

    g_eng.vg = nvgCreateGLES3(NVG_ANTIALIAS | NVG_STENCIL_STROKES);
    g_eng.ui.ApplyTheme(KTUI::Theme::SilverFang);

    if (!g_eng.app.configFilePath.empty()) {
        g_eng.ui.LoadConfig(g_eng.app.configFilePath);
        std::string savedDir = g_eng.ui.GetConfigStr("last_dir");
        if (!savedDir.empty()) g_eng.app.currentDir = savedDir;
        g_eng.app.ignoreAudioFocus = (g_eng.ui.GetConfigStr("ignore_focus", "1") != "0");
        std::string favStr = g_eng.ui.GetConfigStr("bookmarks");
        if (!favStr.empty()) {
            g_eng.app.bookmarks.clear();
            std::stringstream ss(favStr);
            std::string item;
            while (std::getline(ss, item, '|')) {
                if (!item.empty()) g_eng.app.bookmarks.push_back(item);
            }
        }
    }

    g_eng.ui.InitGLES3(g_eng.vg, density);
    g_eng.ui.LoadIconFontFromMemory(
        KTUI::kIconFontTTF.data(),
        static_cast<int>(KTUI::kIconFontTTF.size())
    );
    g_eng.ui.onRequestRedraw = OnRequestRedrawJNI;
    g_eng.ui.onRasterizeGlyph = [](uint32_t cp, int cellSize, std::vector<uint8_t>& outRgba) -> bool {
        if (!g_eng.midRasterGlyph) return false;
        bool ok = false;
        WithJNIEnv([&](JNIEnv* env) {
            auto arr = static_cast<jbyteArray>(
                env->CallObjectMethod(g_eng.activityObj, g_eng.midRasterGlyph,
                                      static_cast<jint>(cp), static_cast<jint>(cellSize))
            );
            if (arr) {
                jsize len = env->GetArrayLength(arr);
                if (len > 0) {
                    outRgba.resize(static_cast<size_t>(len));
                    env->GetByteArrayRegion(arr, 0, len, reinterpret_cast<jbyte*>(outRgba.data()));
                    ok = true;
                }
                env->DeleteLocalRef(arr);
            }
        });
        return ok;
    };

    g_eng.app.needsStoragePermission = !CheckStoragePermJNI();
    g_eng.app.onRequestStoragePermission = OpenStoragePermJNI;
    g_eng.app.onOpenUrl = [](const std::string& u) { CallVoidStringMethodJNI(g_eng.midOpenUrl, u); };
    g_eng.app.onCheckUpdate = [](const std::string& v) { CallVoidStringMethodJNI(g_eng.midCheckUpdate, v); };
    g_eng.app.onSaveConfig = SavePlayerConfig;
    g_eng.app.onSyncNotification = SyncNotificationJNI;
    g_eng.app.onIgnoreFocusChanged = [](bool ign) {
        if (g_eng.midIgnoreFocus) {
            WithJNIEnv([&](JNIEnv* env) {
                env->CallVoidMethod(g_eng.activityObj, g_eng.midIgnoreFocus, static_cast<jboolean>(ign));
            });
        }
    };
    g_eng.app.onIgnoreFocusChanged(g_eng.app.ignoreAudioFocus);
    g_eng.app.engine.onMetadataChanged = SyncNotificationJNI;
    g_eng.app.RefreshDirectory();
}

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_PlaybackService_nativeMediaCommand(JNIEnv*, jclass, jint cmd) {
    {
        std::lock_guard<std::mutex> lock(g_eng.appMutex);
        if (cmd == 0) g_eng.app.engine.TogglePlayPause();
        else if (cmd == 1) g_eng.app.PlayNext(false);
        else if (cmd == 2) g_eng.app.PlayPrevious();
        else if (cmd == 3) g_eng.app.engine.StopAndClose();
        else if (cmd == 4) g_eng.app.engine.SetPaused(true);
        else if (cmd == 5) {
            int nextMode = (static_cast<int>(g_eng.app.repeatMode) + 1) % 3;
            g_eng.app.repeatMode = static_cast<WorickBPlayer::RepeatMode>(nextMode);
            const char* msg = (nextMode == 0) ? "Repetir: Off"
                            : (nextMode == 1) ? "Repetir: Pasta" : "Repetir: 1 Faixa";
            g_eng.ui.Toast(msg, g_eng.ui.style.accent, 1500);
        }
    }
    SyncNotificationJNI();
    OnRequestRedrawJNI();
}

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_PlaybackService_nativeMediaSeek(JNIEnv*, jclass, jdouble targetSec) {
    g_eng.app.engine.SeekTo(targetSec);
    SyncNotificationJNI();
}

JNIEXPORT jbyteArray JNICALL
Java_com_worickb_audioplayer_PlaybackService_nativeGetIconFontBytes(JNIEnv* env, jclass) {
    jsize sz = static_cast<jsize>(KTUI::kIconFontTTF.size());
    jbyteArray arr = env->NewByteArray(sz);
    if (arr && sz > 0) {
        env->SetByteArrayRegion(arr, 0, sz, reinterpret_cast<const jbyte*>(KTUI::kIconFontTTF.data()));
    }
    return arr;
}

JNIEXPORT jstring JNICALL
Java_com_worickb_audioplayer_PlaybackService_nativeGetIconGlyph(JNIEnv* env, jclass, jint kind) {
    const char* glyph = KTUI_Icons::RepeatOff;
    if (kind == 1) glyph = KTUI_Icons::Repeat;
    else if (kind == 2) glyph = KTUI_Icons::Repeat1;
    else if (kind == 3) glyph = KTUI_Icons::X;
    return env->NewStringUTF(glyph);
}

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_MainActivity_nativeUpdateResult(JNIEnv* env, jobject, jstring jTag, jstring jUrl, jboolean jNewer, jboolean jErr) {
    g_eng.app.checkingUpdate = false;
    std::string tag, url;
    if (jTag) {
        if (const char* u = env->GetStringUTFChars(jTag, nullptr)) {
            tag = u;
            env->ReleaseStringUTFChars(jTag, u);
        }
    }
    if (jUrl) {
        if (const char* u = env->GetStringUTFChars(jUrl, nullptr)) {
            url = u;
            env->ReleaseStringUTFChars(jUrl, u);
        }
    }
    if (jErr == JNI_TRUE) {
        g_eng.app.updateAvailable = false;
        g_eng.app.updateStatusText = "Sem conexão / Erro";
        g_eng.ui.Toast("Falha ao verificar atualização.", g_eng.ui.style.danger, 2500);
    } else if (jNewer == JNI_TRUE) {
        g_eng.app.updateAvailable = true;
        if (!url.empty()) g_eng.app.latestReleaseUrl = url;
        g_eng.app.updateStatusText = "Nova versão: " + tag;
        g_eng.ui.Toast("Nova versão disponível: " + tag, g_eng.ui.style.success, 3000);
    } else {
        g_eng.app.updateAvailable = false;
        g_eng.app.updateStatusText = "Atualizado";
        g_eng.ui.Toast("Você já está na versão mais recente!", g_eng.ui.style.success, 2500);
    }
}

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_MainActivity_nativeDestroy(JNIEnv*, jobject) {
    SavePlayerConfig();
    if (!g_eng.app.engine.hasTrack.load()) g_eng.app.engine.StopAndClose();
    if (g_eng.vg) {
        nvgDeleteGLES3(g_eng.vg);
        g_eng.vg = nullptr;
    }
}

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_MainActivity_nativeResize(JNIEnv*, jobject, jint w, jint h, jint topInset, jint bottomInset) {
    g_eng.width = w;
    g_eng.height = h;
    g_eng.ui.SetSafeAreaInsets(topInset, bottomInset);
}

JNIEXPORT jint JNICALL
Java_com_worickb_audioplayer_MainActivity_nativeRender(JNIEnv*, jobject) {
    if (g_eng.width <= 0 || g_eng.height <= 0 || !g_eng.vg) return 0;
    if (g_eng.app.needsStoragePermission && CheckStoragePermJNI()) {
        g_eng.app.needsStoragePermission = false;
        g_eng.app.RefreshDirectory();
    }
    g_eng.ui.BeginFrame(g_eng.width, g_eng.height);
    if (g_eng.ui.safeAreaTop > 0) {
        int topDp = static_cast<int>(static_cast<float>(g_eng.ui.safeAreaTop) / std::max(0.01f, g_eng.ui.dpiScale));
        if (topDp > 0) g_eng.ui.Spacing(topDp);
    }
    {
        std::lock_guard<std::mutex> lock(g_eng.appMutex);
        g_eng.app.Render(g_eng.ui);
    }
    g_eng.ui.EndFrame();
    jint uiDelay = static_cast<jint>(g_eng.ui.GetNextFrameDelayMs());
    if (!g_eng.app.engine.isPlaying.load()) return uiDelay;
    if (uiDelay > 0 && uiDelay < 100) return uiDelay;
    return 100;
}

JNIEXPORT void JNICALL
Java_com_worickb_audioplayer_MainActivity_nativeTouch(JNIEnv*, jobject, jint action, jint x, jint y) {
    switch (static_cast<TouchAction>(action)) {
        case TouchAction::Down: g_eng.ui.OnTouchDown(x, y); break;
        case TouchAction::Up:   g_eng.ui.OnTouchUp(x, y);   break;
        case TouchAction::Move: g_eng.ui.OnTouchMove(x, y); break;
        default: break;
    }
}

} // extern "C"
