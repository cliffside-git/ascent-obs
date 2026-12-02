#include "obs_control/commands/command_swap_to_follow_window.h"
#include "obs_control/obs_utils.h"
#include "obs_control/obs.h"

using namespace obs_control;

//------------------------------------------------------------------------------
CommandSwapToFollowWindow::CommandSwapToFollowWindow(
    OBS* obs, OBSControlCommunications* communications)
    : Command(obs, communications) {}

//------------------------------------------------------------------------------
CommandSwapToFollowWindow::~CommandSwapToFollowWindow() {}

//------------------------------------------------------------------------------
// virtual
void CommandSwapToFollowWindow::Perform(int identifier, OBSData& data) {
  __super::obs_->SwapToFollowWindow(identifier, data);
}
