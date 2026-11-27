#include "game/pause_menu.h"

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kClsMain = 0x004e26c8, kClsConfirm = 0x004e2730, kWMain = 0x004e2530, kWConfirm = 0x004e2638;
enum Fn : uint32_t { kResume = 0x004adf20, kOpenConfirm = 0x004adf40, kEnterConfirm = 0x004adf60, kConfirmQuit = 0x004adf70, kCancelQuit = 0x004adf90 };

}  // namespace

PauseMenu::PauseMenu(ui::System& system, Host& host, bool& gameplaySuspended) : system_(system), host_(host), suspended_(gameplaySuspended) { bindHandlers(); }

void PauseMenu::bindHandlers() {
  clsMain_ = system_.classAt(kClsMain);
  clsConfirm_ = system_.classAt(kClsConfirm);
  wMain_ = system_.widgetAt(kWMain);
  wConfirm_ = system_.widgetAt(kWConfirm);
  ui::System& u = system_;
  u.bind(kResume, [](ui::Instance& i, int) {
    ORIG_ADDR(0x004adf20);  // ResumeGameFromPauseMenu
    i.state = 3;
    return 1;
  });
  u.bind(kOpenConfirm, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004adf40);  // OpenPauseQuitConfirmPage
    system_.switchClass(i, clsConfirm_);
    return 1;
  });
  u.bind(kEnterConfirm, [this](ui::Instance&, int) {
    ORIG_ADDR(0x004adf60);  // EnterPauseQuitConfirmPage: focus on No (index 2)
    system_.widget(wConfirm_).index = 2;
    return 0;
  });
  u.bind(kConfirmQuit, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004adf70);  // ConfirmPauseQuitGame
    host_.enableCinematicScene();
    i.state = 3;
    return 1;
  });
  u.bind(kCancelQuit, [this](ui::Instance& i, int) {
    ORIG_ADDR(0x004adf90);  // CancelPauseQuitConfirm
    system_.switchClass(i, clsMain_);
    return 1;
  });
}

void PauseMenu::initialize(ui::Instance& inst, int activeObjects) {
  ORIG_ADDR(0x004addb0);  // InitializePauseMenuScreen
  inst.cls = clsMain_;
  system_.widget(wMain_).index = 1;  // focus on Resume
  system_.applyObjectFlagsToList(wMain_, 0x40000200, false);
  system_.applyObjectFlagsToList(wConfirm_, 0x40000200, false);
  const bool alone = activeObjects < 2;
  system_.setRenderFlagBits(system_.cls(clsMain_), 0x40000800, alone);
  system_.setRenderFlagBits(system_.cls(clsConfirm_), 0x40000800, alone);
  system_.activate(inst);
  suspended_ = true;
  savedInputConfig_ = host_.inputConfigIndex();
  host_.applyInputBindings(0);
  host_.startTimer();
  host_.suspendAudio();
  host_.resetPlayerControl();  // already done by `ApplyInputBindings`; the original repeats it
  host_.setPlayerControlHidden(false);
}

void PauseMenu::release() {
  ORIG_ADDR(0x004adeb0);  // RestoreGameplayAfterPause
  suspended_ = false;
  host_.applyInputBindings(savedInputConfig_);
  host_.resumeAudio();
  host_.stopTimer();
  host_.sleep(500);
  host_.resetInputRepeat();
  host_.flushInputBuffers();
  host_.setPlayerControlHidden(true);
}

}  // namespace omikron::game
