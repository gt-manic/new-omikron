#pragma once

#include "game/ui_objects.h"

namespace omikron::game {

// Pause screen (I2D screen 0x1F "PAUSE GAME"). `MainLoop` (0x439310) opens it on Escape while `g_nGameplaySuspended` is 0.
// It does not pause the player (screen-table flag 0x40000) but freezes the game: `g_nGameplaySuspended` = 1 gives dt = 0 from
// the next frame. Pages: Resume (initial focus) and Main Menu, which opens Yes / No (initial focus No); Yes calls
// `EnableCinematicScene` (the intro script restarts, hence the start menu) and closes. Back and close keys do nothing
// (no 0x10 / 0x20 class flags).
//
// When the pause is the only open UI object (`CountActiveObjects() < 2`) both classes get 0x40000800: no full-screen black
// background, so the world stays visible, and the `SetUiViewport` veil is darkest (alpha 0x64). Otherwise (Sneak below) it is drawn.
//
// Input bindings, the `GetElapsedTime` clock (`game/elapsed_clock`), sound, `Sleep(500)` and input flushes go through the host.
class PauseMenu {
 public:
  class Host {
   public:
    virtual ~Host() = default;
    // `ResetPersoControlSlot(player)`: clears the player's action queue (`ApplyInputBindings` does it too).
    virtual void resetPlayerControl() {}
    // `SetPersoControlHidden(player, arg)`: 0 sets the player's input-disabled flag, 1 clears it (`CharacterControl::setHiddenArgument`).
    virtual void setPlayerControlHidden(bool /*argument*/) {}
    // `EnableCinematicScene` @ 0x00409090.
    virtual void enableCinematicScene() {}
    // `GetInputConfigIndex` (0x45c070): binding family (0 adventure, 1 swim, 2 shoot, 3 fight). `ApplyInputBindings` (0x45bff0)
    // applies one and also clears the player's action queue.
    virtual int inputConfigIndex() { return 0; }
    virtual void applyInputBindings(int /*family*/) {}
    // `StartTimer` (0x412120) freezes `GetElapsedTime`, `StopTimer` (0x412140) resumes it.
    virtual void startTimer() {}
    virtual void stopTimer() {}
    // Open: `PauseAllVoices`, `StopStreamSound`, `StopMusicSound`. Resume: `PlayMusicSound`, `PlayStreamSound`, `ResumeAllVoices`.
    virtual void suspendAudio() {}
    virtual void resumeAudio() {}
    // `Sleep(500)` in `RestoreGameplayAfterPause`: a real wait, invisible to the replay virtual clock.
    virtual void sleep(uint32_t /*ms*/) {}
    // `ResetInputRepeat` (0x43e4e0) then `FlushInputBuffers` (0x43e4f0); see `CharacterGlobals::inputFlushes`.
    virtual void resetInputRepeat() {}
    virtual void flushInputBuffers() {}
  };

  // `gameplaySuspended`: `g_nGameplaySuspended`.
  PauseMenu(ui::System& system, Host& host, bool& gameplaySuspended);

  // `InitializePauseMenuScreen`; `activeObjects`: `CountActiveObjects()`, including the pause instance.
  void initialize(ui::Instance& inst, int activeObjects);
  // The part of `RestoreGameplayAfterPause` after `ReleaseObjectSlot`: the game resumes, the player gets control back.
  void release();

 private:
  void bindHandlers();

  ui::System& system_;
  Host& host_;
  bool& suspended_;
  int clsMain_ = -1, clsConfirm_ = -1, wMain_ = -1, wConfirm_ = -1;
  int savedInputConfig_ = 0;  // `g_nPauseSavedInputConfig`
};

}  // namespace omikron::game
