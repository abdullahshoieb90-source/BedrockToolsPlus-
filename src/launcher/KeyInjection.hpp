#pragma once

// Android key bridge used when the native
// ContainerManagerController::closeContainers() path is unavailable or did not
// close a finished container screen promptly - which is every build the
// container ABI was not verified on, so this is the close path that normally
// runs.
//
// Two routes, both through MainActivity.mInstance:
//   * On Android's UI thread: Activity.dispatchKeyEvent(KeyEvent), so the
//     launcher's own Kotlin override sees the event too.
//   * Anywhere else - the usual case, since a close is requested from the game
//     update hook: MainActivity.nativeKeyHandler(keyCode, action), the game's
//     own key entry point that dispatchKeyEvent() itself calls. It is a native
//     method, so Android's UI-thread rule for View dispatch does not apply.
// Neither route uses an offset or a vtable slot, so both work on any build.
// Host builds return false.

namespace bedrocktools::launcher {

enum GameKey {
    GameKeyEscape = 4,
    GameKeyBack = 4,
};

// Requests the game to leave the current screen using the launcher key path.
// Returns true only when both key events were delivered without a JNI failure.
bool closeGameScreen();

// Injects a key event into the game. Only the Back/Escape key is supported.
bool injectGameKey(GameKey key);

} // namespace bedrocktools::launcher
