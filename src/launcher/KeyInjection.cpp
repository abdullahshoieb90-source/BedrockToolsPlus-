#include "KeyInjection.hpp"

#include "ExternalButtonRefresh.hpp"

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace bedrocktools::launcher {
namespace {

#if defined(__ANDROID__)

constexpr const char* kMainActivityName = "com/mojang/minecraftpe/MainActivity";
constexpr jint kKeyEventActionDown = 0;
constexpr jint kKeyEventActionUp = 1;
constexpr jint kKeyEventCodeBack = 4;

void clearException(JNIEnv* env) {
    if (env && env->ExceptionCheck()) env->ExceptionClear();
}

// Android's View/Activity dispatch is UI-thread-only. Refuse to call it from
// the game update thread instead of assuming the two threads are the same.
bool onAndroidUiThread(JNIEnv* env) {
    jclass looperClass = env->FindClass("android/os/Looper");
    if (!looperClass || env->ExceptionCheck()) {
        clearException(env);
        if (looperClass) env->DeleteLocalRef(looperClass);
        return false;
    }
    const jmethodID getMainLooper =
        env->GetStaticMethodID(looperClass, "getMainLooper", "()Landroid/os/Looper;");
    const jmethodID myLooper =
        env->GetStaticMethodID(looperClass, "myLooper", "()Landroid/os/Looper;");
    if (!getMainLooper || !myLooper || env->ExceptionCheck()) {
        clearException(env);
        env->DeleteLocalRef(looperClass);
        return false;
    }
    jobject mainLooper = env->CallStaticObjectMethod(looperClass, getMainLooper);
    jobject currentLooper = env->CallStaticObjectMethod(looperClass, myLooper);
    bool same = false;
    if (mainLooper && currentLooper && !env->ExceptionCheck()) {
        const jmethodID equals =
            env->GetMethodID(looperClass, "equals", "(Ljava/lang/Object;)Z");
        if (equals) same = env->CallBooleanMethod(currentLooper, equals, mainLooper) == JNI_TRUE;
    }
    clearException(env);
    if (mainLooper) env->DeleteLocalRef(mainLooper);
    if (currentLooper) env->DeleteLocalRef(currentLooper);
    env->DeleteLocalRef(looperClass);
    return same;
}

// MainActivity.nativeKeyHandler(keyCode, action) is the game's own key entry
// point: its dispatchKeyEvent() calls exactly this before falling back to the
// View hierarchy. Being a native method, it carries no Android UI-thread
// requirement - that requirement belongs to Activity/View dispatch, which is
// why the path above is gated. This one can therefore be used from the game
// update thread, which is where a finished container session asks to close.
//
// Returns true only when the game reported that it consumed the key; a screen
// that is listening for Back consumes it and closes itself, which is what the
// close request wants. Nothing here is offset- or vtable-derived.
bool dispatchBackThroughGame(JNIEnv* env, jclass activityClass, jobject activity) {
    const jmethodID keyHandler = env->GetMethodID(activityClass, "nativeKeyHandler", "(II)Z");
    if (!keyHandler) {
        clearException(env);
        return false;
    }

    const jboolean downResult = env->CallBooleanMethod(
        activity, keyHandler, kKeyEventCodeBack, kKeyEventActionDown);
    if (env->ExceptionCheck()) {
        clearException(env);
        return false;
    }
    const jboolean upResult = env->CallBooleanMethod(
        activity, keyHandler, kKeyEventCodeBack, kKeyEventActionUp);
    if (env->ExceptionCheck()) {
        clearException(env);
        return false;
    }
    return downResult == JNI_TRUE || upResult == JNI_TRUE;
}

bool dispatchBack(JNIEnv* env) {
    if (!env) return false;
    const bool uiThread = onAndroidUiThread(env);

    jclass activityClass = env->FindClass(kMainActivityName);
    if (!activityClass || env->ExceptionCheck()) {
        clearException(env);
        if (activityClass) env->DeleteLocalRef(activityClass);
        return false;
    }

    bool dispatched = false;
    jobject activity = nullptr;
    jclass keyEventClass = nullptr;
    jobject down = nullptr;
    jobject up = nullptr;

    const jfieldID instanceField = env->GetStaticFieldID(
        activityClass, "mInstance", "Lcom/mojang/minecraftpe/MainActivity;");
    const jmethodID isFinishing = env->GetMethodID(activityClass, "isFinishing", "()Z");
    const jmethodID dispatch = env->GetMethodID(
        activityClass, "dispatchKeyEvent", "(Landroid/view/KeyEvent;)Z");
    clearException(env);
    if (!instanceField || !isFinishing) goto cleanup;

    activity = env->GetStaticObjectField(activityClass, instanceField);
    if (!activity || env->ExceptionCheck()) {
        clearException(env);
        goto cleanup;
    }
    if (env->CallBooleanMethod(activity, isFinishing) == JNI_TRUE || env->ExceptionCheck()) {
        clearException(env);
        goto cleanup;
    }

    // Off the UI thread - the normal case, because a close is requested from
    // the game update hook - Activity dispatch is not allowed, so the key goes
    // to the game's own handler instead of the request being dropped.
    // A build without the Activity method still has the game's handler, so the
    // Activity path is taken only when it exists and this is its thread.
    if (!uiThread || !dispatch) {
        dispatched = dispatchBackThroughGame(env, activityClass, activity);
        goto cleanup;
    }

    keyEventClass = env->FindClass("android/view/KeyEvent");
    if (!keyEventClass || env->ExceptionCheck()) {
        clearException(env);
        goto cleanup;
    }
    {
        const jmethodID constructor = env->GetMethodID(keyEventClass, "<init>", "(II)V");
        if (!constructor || env->ExceptionCheck()) {
            clearException(env);
            goto cleanup;
        }
        down = env->NewObject(keyEventClass, constructor, kKeyEventActionDown, kKeyEventCodeBack);
        if (!down || env->ExceptionCheck()) {
            clearException(env);
            goto cleanup;
        }
        up = env->NewObject(keyEventClass, constructor, kKeyEventActionUp, kKeyEventCodeBack);
        if (!up || env->ExceptionCheck()) {
            clearException(env);
            goto cleanup;
        }
    }

    // dispatchKeyEvent() is a normal Java virtual call: the launcher's Kotlin
    // MinecraftActivity override runs before MainActivity's nativeKeyHandler,
    // so on the UI thread this is the fuller path and is preferred. Never
    // synthesize a native callback with nativeRunNativeCallbackOnUiThread().
    {
        const jboolean downResult = env->CallBooleanMethod(activity, dispatch, down);
        if (env->ExceptionCheck()) {
            clearException(env);
            goto cleanup;
        }
        const jboolean upResult = env->CallBooleanMethod(activity, dispatch, up);
        if (env->ExceptionCheck()) {
            clearException(env);
            goto cleanup;
        }
        dispatched = downResult == JNI_TRUE && upResult == JNI_TRUE;
        // The launcher override can decline the event without the game ever
        // seeing it. Hand it to the game's own key entry point before giving
        // up, the same one the Activity path would have reached.
        if (!dispatched) dispatched = dispatchBackThroughGame(env, activityClass, activity);
    }

cleanup:
    if (down) env->DeleteLocalRef(down);
    if (up) env->DeleteLocalRef(up);
    if (keyEventClass) env->DeleteLocalRef(keyEventClass);
    if (activity) env->DeleteLocalRef(activity);
    env->DeleteLocalRef(activityClass);
    return dispatched;
}

bool withEnv(void (*function)(JNIEnv*, bool&)) {
    auto* vm = static_cast<JavaVM*>(bedrocktools::launcher::javaVm());
    if (!vm) return false;

    JNIEnv* env = nullptr;
    const jint state = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (state == JNI_OK && env) {
        bool result = false;
        function(env, result);
        return result;
    }
    if (state != JNI_EDETACHED) return false;

    JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>("BedrockToolsPlus/KeyInjection"),
                          nullptr};
    if (vm->AttachCurrentThread(&env, &args) != JNI_OK || !env) return false;
    bool result = false;
    function(env, result);
    vm->DetachCurrentThread();
    return result;
}

#endif

} // namespace

bool closeGameScreen() {
#if defined(__ANDROID__)
    return withEnv([](JNIEnv* env, bool& result) { result = dispatchBack(env); });
#else
    return false;
#endif
}

bool injectGameKey(GameKey key) {
    if (key != GameKeyEscape && key != GameKeyBack) return false;
    return closeGameScreen();
}

} // namespace bedrocktools::launcher
