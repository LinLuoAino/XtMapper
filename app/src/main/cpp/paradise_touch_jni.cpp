// paradise_touch_jni.cpp — paradise_driver 触摸注入的 JNI 桥
//
// 运行在 XtMapper 的 root server 进程（RemoteService / RootRemoteService，uid 0）。
// paradise 驱动只放行 root 进程通过 reboot magic 获取 fd，所以直接在这里持有
// paradise_driver 实例，把 touch_down/touch_move/touch_up 暴露给 Kotlin 后端。
// 外部 API（paradise_api.h / ioctl 协议）不做任何改动。
#include <jni.h>

#include <mutex>

#include "paradise_api.h"

namespace {

std::mutex g_lock;
paradise_driver* g_driver = nullptr;
constexpr int kParadiseSlots = 10;

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_xtr_keymapper_server_ParadiseTouchNative_nativeConnect(JNIEnv* /*env*/, jclass /*clazz*/,
                                                            jint width, jint height) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_driver) {
        delete g_driver;
        g_driver = nullptr;
    }
    if (width <= 1 || height <= 1) return JNI_FALSE;

    auto* driver = new paradise_driver();
    // touch_init 在未连上驱动（fd < 0）时会直接返回 false，一并当作连接失败
    if (!driver->touch_init(width, height)) {
        delete driver;
        return JNI_FALSE;
    }
    g_driver = driver;
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_xtr_keymapper_server_ParadiseTouchNative_nativeDown(JNIEnv* /*env*/, jclass /*clazz*/,
                                                         jint slot, jint x, jint y) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_driver || slot < 0 || slot >= kParadiseSlots) return JNI_FALSE;
    return g_driver->touch_down(slot, x, y) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_xtr_keymapper_server_ParadiseTouchNative_nativeMove(JNIEnv* /*env*/, jclass /*clazz*/,
                                                         jint slot, jint x, jint y) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_driver || slot < 0 || slot >= kParadiseSlots) return JNI_FALSE;
    return g_driver->touch_move(slot, x, y) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_xtr_keymapper_server_ParadiseTouchNative_nativeUp(JNIEnv* /*env*/, jclass /*clazz*/,
                                                       jint slot) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_driver || slot < 0 || slot >= kParadiseSlots) return JNI_FALSE;
    return g_driver->touch_up(slot) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_xtr_keymapper_server_ParadiseTouchNative_nativeRelease(JNIEnv* /*env*/, jclass /*clazz*/) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (!g_driver) return;
    for (int slot = 0; slot < kParadiseSlots; ++slot) g_driver->touch_up(slot);
    delete g_driver;
    g_driver = nullptr;
}

}  // extern "C"
