#pragma once

// Best-effort Android launcher key bridge used only as a fallback when the
// native ContainerManagerController::closeContainers() path did not close a
// finished container screen promptly.
//
// The launcher exposes MainActivity.mInstance and the same nativeKeyHandler()
// entry point that its dispatchKeyEvent() calls. This is deliberately not the
// primary close mechanism: neither the game's close behavior nor the calling
// thread is proven by the launcher sources. Host builds return false.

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
