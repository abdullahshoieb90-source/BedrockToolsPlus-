// Unit tests for the launcher key bridge (Android JNI path).
//
// Chest Stealer's Auto Close asks the native ContainerManagerController to
// close the screen first; this bridge takes over whenever that path is not
// available, which is every build the container ABI was not verified on - so
// it is the close path that normally runs. Because it synthesizes Android
// input, the risky parts are the ones tested here:
//
//   * Activity.dispatchKeyEvent() is UI-thread-only, and a close is requested
//     from the game update thread. Refusing there is what made "Auto Close
//     does not work": the key must instead go to MainActivity.nativeKeyHandler,
//     the game's own entry point that dispatchKeyEvent() itself calls, which
//     is a native method with no UI-thread rule. On the UI thread the fuller
//     Activity path is still preferred, and a launcher override that declines
//     the event must not end the attempt.
//   * MainActivity.mInstance can be null (no activity yet) or point at an
//     activity that is already finishing; neither may be dispatched to.
//   * every JNI local reference the bridge creates has to be released on all
//     exit paths, including the early-out ones, and pending exceptions have
//     to be cleared before returning to the game.
//   * a detached native thread must attach and detach exactly once.
//   * only Back/Escape is accepted; any other key is rejected without
//     touching JNI at all.
//
// The launcher/Android classes are faked through tests/fakejni/jni.h hooks, so
// the production launcher/KeyInjection.cpp translation unit is compiled and
// exercised directly on the host. Nothing here proves what the *game* does
// with the key event - only what the bridge sends and how it cleans up.
//
// Build and run standalone:
//     g++ -std=c++20 -Wall -Wextra -I src -I include -I tests/fakejni
//         tests/keyinjection_test.cpp -o /tmp/keyinjection_test
//     /tmp/keyinjection_test

#include "fakejni/jni.h"

#include "launcher/ExternalButtonRefresh.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
JavaVM* g_currentVm = nullptr;
}

// KeyInjection asks the launcher for the VM the preloader handed over. The
// real definition lives in ExternalButtonRefresh.cpp, which drags in the whole
// overlay bridge; the test owns it instead.
namespace bedrocktools::launcher {
void* javaVm() { return g_currentVm; }
} // namespace bedrocktools::launcher

// The implementation under test is compiled for the Android JNI path.
#define __ANDROID__ 1
#include "launcher/KeyInjection.cpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) std::printf("  ok   %s\n", what);
    else { std::printf("  FAIL %s\n", what); ++g_failures; }
}

// ---------------------------------------------------------------------------
// Fake Android object model
// ---------------------------------------------------------------------------

struct FakeClass : _jclass {
    std::string name;
};

struct FakeObject : _jobject {
    std::string kind;
    int action = -1; // KeyEvent only
    int code = -1;   // KeyEvent only
};

_jmethodID g_mGetMainLooper;
_jmethodID g_mMyLooper;
_jmethodID g_mEquals;
_jmethodID g_mIsFinishing;
_jmethodID g_mDispatchKeyEvent;
_jmethodID g_mNativeKeyHandler;
_jmethodID g_mKeyEventCtor;
_jfieldID g_fInstance;

FakeClass g_looperClass;
FakeClass g_activityClass;
FakeClass g_keyEventClass;

FakeObject g_mainLooper;
FakeObject g_otherLooper;
FakeObject g_activity;

struct Dispatched {
    int action;
    int code;
};

struct World {
    // Configuration.
    bool looperClassFound = true;
    bool onUiThread = true;
    bool activityClassFound = true;
    bool hasInstanceField = true;
    bool activityPresent = true;
    bool activityFinishing = false;
    bool keyEventClassFound = true;
    bool keyEventCtorFound = true;
    bool dispatchAccepts = true;
    bool throwOnSecondDispatch = false;
    // MainActivity.nativeKeyHandler(int keyCode, int action): the game's own
    // key entry point. `found` models a build that does not declare it.
    bool keyHandlerFound = true;
    bool keyHandlerConsumes = true;
    bool dispatchKeyEventFound = true;

    // Observations.
    std::vector<std::string> classLookups;
    std::vector<Dispatched> dispatched;   // Activity.dispatchKeyEvent
    std::vector<Dispatched> gameKeys;     // MainActivity.nativeKeyHandler
    std::vector<jobject> created;  // local refs handed to the bridge
    std::vector<jobject> released; // local refs it deleted
    int attachCalls = 0;
    int detachCalls = 0;
    int dispatchCalls = 0;
    int keyHandlerCalls = 0;
    bool pendingException = false;
    bool exceptionLeftPending = false;

    // Real JNI hands out a distinct local reference per call, even for the
    // same object, so the counts have to match per object: one release for
    // every reference handed to the bridge, no more and no fewer.
    static int countOf(const std::vector<jobject>& refs, jobject wanted) {
        int count = 0;
        for (jobject ref : refs) {
            if (ref == wanted) ++count;
        }
        return count;
    }

    bool leakedRefs() const {
        for (jobject ref : created) {
            if (countOf(released, ref) < countOf(created, ref)) return true;
        }
        return false;
    }

    bool overReleasedRefs() const {
        for (jobject ref : released) {
            if (countOf(released, ref) > countOf(created, ref)) return true;
        }
        return false;
    }
};

World g_world;
JNIEnv g_env;
JavaVM g_vm;

jobject track(jobject object) {
    if (object) g_world.created.push_back(object);
    return object;
}

jclass hk_FindClass(JNIEnv*, const char* name) {
    g_world.classLookups.emplace_back(name);
    if (std::strcmp(name, "android/os/Looper") == 0) {
        if (!g_world.looperClassFound) { g_world.pendingException = true; return nullptr; }
        return static_cast<jclass>(track(&g_looperClass));
    }
    if (std::strcmp(name, "com/mojang/minecraftpe/MainActivity") == 0) {
        if (!g_world.activityClassFound) { g_world.pendingException = true; return nullptr; }
        return static_cast<jclass>(track(&g_activityClass));
    }
    if (std::strcmp(name, "android/view/KeyEvent") == 0) {
        if (!g_world.keyEventClassFound) { g_world.pendingException = true; return nullptr; }
        return static_cast<jclass>(track(&g_keyEventClass));
    }
    g_world.pendingException = true;
    return nullptr;
}

jmethodID hk_GetStaticMethodID(JNIEnv*, jclass, const char* name, const char*) {
    if (std::strcmp(name, "getMainLooper") == 0) return &g_mGetMainLooper;
    if (std::strcmp(name, "myLooper") == 0) return &g_mMyLooper;
    g_world.pendingException = true;
    return nullptr;
}

jmethodID hk_GetMethodID(JNIEnv*, jclass clazz, const char* name, const char* signature) {
    if (std::strcmp(name, "equals") == 0) return &g_mEquals;
    if (std::strcmp(name, "isFinishing") == 0) return &g_mIsFinishing;
    if (std::strcmp(name, "dispatchKeyEvent") == 0) {
        if (!g_world.dispatchKeyEventFound) { g_world.pendingException = true; return nullptr; }
        return &g_mDispatchKeyEvent;
    }
    if (std::strcmp(name, "nativeKeyHandler") == 0) {
        // The real method takes (keyCode, action) and answers whether the game
        // consumed the key; a wrong signature must not resolve.
        if (!g_world.keyHandlerFound || std::strcmp(signature, "(II)Z") != 0) {
            g_world.pendingException = true;
            return nullptr;
        }
        return &g_mNativeKeyHandler;
    }
    if (std::strcmp(name, "<init>") == 0 && clazz == static_cast<jclass>(&g_keyEventClass)) {
        if (!g_world.keyEventCtorFound) { g_world.pendingException = true; return nullptr; }
        return &g_mKeyEventCtor;
    }
    g_world.pendingException = true;
    return nullptr;
}

jfieldID hk_GetStaticFieldID(JNIEnv*, jclass, const char* name, const char*) {
    if (std::strcmp(name, "mInstance") == 0 && g_world.hasInstanceField) return &g_fInstance;
    g_world.pendingException = true;
    return nullptr;
}

jobject hk_GetStaticObjectField(JNIEnv*, jclass, jfieldID field) {
    if (field != &g_fInstance || !g_world.activityPresent) return nullptr;
    return track(&g_activity);
}

jobject hk_CallStaticObjectMethodV(JNIEnv*, jclass, jmethodID method, va_list) {
    if (method == &g_mGetMainLooper) return track(&g_mainLooper);
    if (method == &g_mMyLooper) return track(g_world.onUiThread ? &g_mainLooper : &g_otherLooper);
    g_world.pendingException = true;
    return nullptr;
}

jboolean hk_CallBooleanMethodV(JNIEnv*, jobject self, jmethodID method, va_list args) {
    if (method == &g_mEquals) {
        auto* other = va_arg(args, jobject);
        return self == other ? JNI_TRUE : JNI_FALSE;
    }
    if (method == &g_mIsFinishing) {
        return g_world.activityFinishing ? JNI_TRUE : JNI_FALSE;
    }
    if (method == &g_mNativeKeyHandler) {
        const int code = va_arg(args, int);
        const int action = va_arg(args, int);
        ++g_world.keyHandlerCalls;
        g_world.gameKeys.push_back({action, code});
        return g_world.keyHandlerConsumes ? JNI_TRUE : JNI_FALSE;
    }
    if (method == &g_mDispatchKeyEvent) {
        auto* event = static_cast<FakeObject*>(va_arg(args, jobject));
        ++g_world.dispatchCalls;
        if (g_world.throwOnSecondDispatch && g_world.dispatchCalls == 2) {
            g_world.pendingException = true;
            return JNI_FALSE;
        }
        if (event) g_world.dispatched.push_back({event->action, event->code});
        return g_world.dispatchAccepts ? JNI_TRUE : JNI_FALSE;
    }
    g_world.pendingException = true;
    return JNI_FALSE;
}

// KeyEvent instances are allocated per call so the two events stay distinct.
std::vector<FakeObject*>& keyEvents() {
    static std::vector<FakeObject*> events;
    return events;
}

jobject hk_NewObjectV(JNIEnv*, jclass clazz, jmethodID method, va_list args) {
    if (clazz != static_cast<jclass>(&g_keyEventClass) || method != &g_mKeyEventCtor) {
        g_world.pendingException = true;
        return nullptr;
    }
    auto* event = new FakeObject();
    event->kind = "KeyEvent";
    event->action = va_arg(args, int);
    event->code = va_arg(args, int);
    keyEvents().push_back(event);
    return track(event);
}

jboolean hk_ExceptionCheck(JNIEnv*) { return g_world.pendingException ? JNI_TRUE : JNI_FALSE; }
void hk_ExceptionClear(JNIEnv*) { g_world.pendingException = false; }

void hk_DeleteLocalRef(JNIEnv*, jobject object) {
    if (object) g_world.released.push_back(object);
}

jint hk_GetEnv(JavaVM*, void** env, jint) {
    *env = &g_env;
    return JNI_OK;
}

jint hk_GetEnvDetached(JavaVM*, void** env, jint) {
    *env = nullptr;
    return JNI_EDETACHED;
}

jint hk_AttachCurrentThread(JavaVM*, JNIEnv** env, void*) {
    ++g_world.attachCalls;
    *env = &g_env;
    return JNI_OK;
}

jint hk_AttachCurrentThreadFails(JavaVM*, JNIEnv** env, void*) {
    ++g_world.attachCalls;
    *env = nullptr;
    return JNI_ERR;
}

jint hk_DetachCurrentThread(JavaVM*) {
    ++g_world.detachCalls;
    return JNI_OK;
}

void resetWorld() {
    for (FakeObject* event : keyEvents()) delete event;
    keyEvents().clear();
    g_world = World{};

    g_looperClass.name = "android/os/Looper";
    g_activityClass.name = "com/mojang/minecraftpe/MainActivity";
    g_keyEventClass.name = "android/view/KeyEvent";
    g_mainLooper.kind = "mainLooper";
    g_otherLooper.kind = "gameThreadLooper";
    g_activity.kind = "MainActivity";

    g_env = JNIEnv{};
    g_env.FindClassFn = hk_FindClass;
    g_env.GetStaticMethodIDFn = hk_GetStaticMethodID;
    g_env.GetMethodIDFn = hk_GetMethodID;
    g_env.GetStaticFieldIDFn = hk_GetStaticFieldID;
    g_env.GetStaticObjectFieldFn = hk_GetStaticObjectField;
    g_env.CallStaticObjectMethodVFn = hk_CallStaticObjectMethodV;
    g_env.CallBooleanMethodVFn = hk_CallBooleanMethodV;
    g_env.NewObjectVFn = hk_NewObjectV;
    g_env.ExceptionCheckFn = hk_ExceptionCheck;
    g_env.ExceptionClearFn = hk_ExceptionClear;
    g_env.DeleteLocalRefFn = hk_DeleteLocalRef;

    g_vm = JavaVM{};
    g_vm.GetEnvFn = hk_GetEnv;
    g_vm.AttachCurrentThreadFn = hk_AttachCurrentThread;
    g_vm.DetachCurrentThreadFn = hk_DetachCurrentThread;
    g_currentVm = &g_vm;
}

bool lookedUp(const char* name) {
    for (const std::string& entry : g_world.classLookups) {
        if (entry == name) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void testNoVm() {
    resetWorld();
    g_currentVm = nullptr;
    check(!bedrocktools::launcher::closeGameScreen(),
          "no JavaVM yet: the bridge reports failure instead of crashing");
    check(g_world.classLookups.empty(), "no JNI work without a VM");
}

// The defect behind "Auto Close does not work": a finished session asks to
// close from the game update hook, which is not Android's UI thread. Activity
// dispatch is not allowed there, so the key goes to the game's own handler
// instead of the request being dropped.
void testGameThreadUsesTheGameKeyHandler() {
    resetWorld();
    g_world.onUiThread = false;
    const bool closed = bedrocktools::launcher::closeGameScreen();
    check(closed, "a call from the game thread closes the screen");
    check(lookedUp("android/os/Looper"), "the thread check actually ran");
    check(g_world.dispatchCalls == 0, "Activity dispatch is not used off the UI thread");
    check(!lookedUp("android/view/KeyEvent"),
          "no Android KeyEvent object is built for the game handler");
    check(g_world.gameKeys.size() == 2, "exactly one down and one up reach the game");
    if (g_world.gameKeys.size() == 2) {
        check(g_world.gameKeys[0].action == 0 && g_world.gameKeys[0].code == 4,
              "the first call is KEYCODE_BACK down");
        check(g_world.gameKeys[1].action == 1 && g_world.gameKeys[1].code == 4,
              "the second call is KEYCODE_BACK up");
    }
    check(!g_world.leakedRefs(), "local refs are released on the game-handler path");
    check(!g_world.overReleasedRefs(), "no local ref is released more often than created");
}

// A build that does not declare the game's key entry point is refused, not
// guessed at - the same rule every other lookup here follows.
void testGameThreadWithoutTheGameKeyHandler() {
    resetWorld();
    g_world.onUiThread = false;
    g_world.keyHandlerFound = false;
    check(!bedrocktools::launcher::closeGameScreen(),
          "no nativeKeyHandler on this build: the close fails instead of guessing");
    check(!g_world.pendingException, "the failed lookup's exception is cleared");
    check(!g_world.leakedRefs(), "local refs are released on that path too");
}

// A finishing activity is still not touched, whichever route would be used.
void testGameThreadDoesNotTouchAFinishingActivity() {
    resetWorld();
    g_world.onUiThread = false;
    g_world.activityFinishing = true;
    check(!bedrocktools::launcher::closeGameScreen(), "a finishing activity is refused");
    check(g_world.keyHandlerCalls == 0, "no key reaches a finishing activity");
    check(!g_world.leakedRefs(), "local refs are released on the finishing path");
}

// The launcher's own dispatchKeyEvent override can decline the event without
// the game ever seeing it. That is not a reason to give up.
void testDeclinedActivityDispatchFallsThroughToTheGame() {
    resetWorld();
    g_world.dispatchAccepts = false;
    check(bedrocktools::launcher::closeGameScreen(),
          "a declined Activity dispatch still reaches the game handler");
    check(g_world.dispatched.size() == 2, "the Activity was tried first");
    check(g_world.gameKeys.size() == 2, "and the game handler after it");
    check(!g_world.leakedRefs(), "local refs are released across both attempts");
}

// Neither route is required on its own: a build without the Activity method
// still has the game's handler.
void testUiThreadWithoutActivityDispatchUsesTheGameHandler() {
    resetWorld();
    g_world.dispatchKeyEventFound = false;
    check(bedrocktools::launcher::closeGameScreen(),
          "no dispatchKeyEvent: the game handler closes the screen");
    check(g_world.dispatchCalls == 0, "nothing was dispatched through the Activity");
    check(g_world.gameKeys.size() == 2, "both events reached the game handler");
    check(!g_world.pendingException, "the failed lookup's exception is cleared");
    check(!g_world.leakedRefs(), "local refs are released");
}

void testMissingActivityInstance() {
    resetWorld();
    g_world.activityPresent = false;
    check(!bedrocktools::launcher::closeGameScreen(),
          "a null MainActivity.mInstance is handled as a failure");
    check(!lookedUp("android/view/KeyEvent"), "no KeyEvent is built without an activity");
    check(!g_world.leakedRefs(), "the activity-class local ref is released");
}

void testMissingInstanceField() {
    resetWorld();
    g_world.hasInstanceField = false;
    check(!bedrocktools::launcher::closeGameScreen(),
          "a launcher without MainActivity.mInstance fails cleanly");
    check(!g_world.pendingException, "the failed field lookup's exception is cleared");
    check(!g_world.leakedRefs(), "no local ref is leaked when the field is missing");
}

void testFinishingActivityIsNotDispatchedTo() {
    resetWorld();
    g_world.activityFinishing = true;
    check(!bedrocktools::launcher::closeGameScreen(),
          "a finishing activity is never dispatched to");
    check(g_world.dispatchCalls == 0, "no key event reaches a finishing activity");
    check(!g_world.leakedRefs(), "local refs are released on the finishing path");
}

void testHappyPathSendsBackDownThenUp() {
    resetWorld();
    const bool closed = bedrocktools::launcher::closeGameScreen();
    check(closed, "an accepted Back press reports success");
    check(g_world.dispatched.size() == 2, "exactly one down and one up event are sent");
    if (g_world.dispatched.size() == 2) {
        check(g_world.dispatched[0].action == 0 && g_world.dispatched[0].code == 4,
              "the first event is KEYCODE_BACK down");
        check(g_world.dispatched[1].action == 1 && g_world.dispatched[1].code == 4,
              "the second event is KEYCODE_BACK up");
    }
    check(!g_world.leakedRefs(), "every local ref created on the happy path is released");
    check(!g_world.overReleasedRefs(), "no local ref is released more often than created");
    check(g_world.attachCalls == 0 && g_world.detachCalls == 0,
          "an already attached thread is used as is");
}

void testRejectedDispatchIsNotReportedAsSuccess() {
    resetWorld();
    g_world.dispatchAccepts = false;
    g_world.keyHandlerConsumes = false;
    check(!bedrocktools::launcher::closeGameScreen(),
          "a key event no one consumes is not reported as a close");
    check(g_world.dispatched.size() == 2, "the Activity route was tried");
    check(g_world.gameKeys.size() == 2, "and so was the game handler");
    check(!g_world.leakedRefs(), "local refs are released when the event is not consumed");
}

void testExceptionDuringDispatchIsCleared() {
    resetWorld();
    g_world.throwOnSecondDispatch = true;
    check(!bedrocktools::launcher::closeGameScreen(),
          "a Java exception during dispatch fails the close");
    check(!g_world.pendingException, "the pending exception is cleared before returning");
    check(!g_world.leakedRefs(), "local refs are released after an exception");
}

void testDetachedThreadAttachesAndDetachesOnce() {
    resetWorld();
    g_vm.GetEnvFn = hk_GetEnvDetached;
    const bool closed = bedrocktools::launcher::closeGameScreen();
    check(closed, "a detached thread can still deliver the key event");
    check(g_world.attachCalls == 1, "the thread attaches exactly once");
    check(g_world.detachCalls == 1, "the thread detaches again afterwards");
}

void testFailedAttachIsNotLeaked() {
    resetWorld();
    g_vm.GetEnvFn = hk_GetEnvDetached;
    g_vm.AttachCurrentThreadFn = hk_AttachCurrentThreadFails;
    check(!bedrocktools::launcher::closeGameScreen(), "a failed attach fails the close");
    check(g_world.detachCalls == 0, "a thread that never attached is not detached");
    check(g_world.classLookups.empty(), "no JNI calls are made without an env");
}

void testOnlyBackIsAccepted() {
    resetWorld();
    check(!bedrocktools::launcher::injectGameKey(static_cast<bedrocktools::launcher::GameKey>(62)),
          "an unsupported key is rejected");
    check(g_world.classLookups.empty(), "an unsupported key touches no JNI");
    check(bedrocktools::launcher::injectGameKey(bedrocktools::launcher::GameKeyEscape),
          "Escape/Back maps onto the Back dispatch");
    check(g_world.dispatched.size() == 2, "the accepted key sends its down/up pair");
}

} // namespace

int main() {
    std::printf("launcher key bridge (Android)\n");
    testNoVm();
    testGameThreadUsesTheGameKeyHandler();
    testGameThreadWithoutTheGameKeyHandler();
    testGameThreadDoesNotTouchAFinishingActivity();
    testDeclinedActivityDispatchFallsThroughToTheGame();
    testUiThreadWithoutActivityDispatchUsesTheGameHandler();
    testMissingActivityInstance();
    testMissingInstanceField();
    testFinishingActivityIsNotDispatchedTo();
    testHappyPathSendsBackDownThenUp();
    testRejectedDispatchIsNotReportedAsSuccess();
    testExceptionDuringDispatchIsCleared();
    testDetachedThreadAttachesAndDetachesOnce();
    testFailedAttachIsNotLeaked();
    testOnlyBackIsAccepted();

    for (FakeObject* event : keyEvents()) delete event;
    keyEvents().clear();

    if (g_failures != 0) {
        std::printf("\n%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nall launcher key bridge checks passed\n");
    return 0;
}
