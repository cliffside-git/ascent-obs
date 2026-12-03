#include "obs_control/commands/command_set_window_view.h"
#include "obs_control/obs_utils.h"
#include "obs_control/obs.h"

using namespace obs_control;

//------------------------------------------------------------------------------
CommandSetWindowView::CommandSetWindowView(
    OBS* obs, OBSControlCommunications* communications)
    : Command(obs, communications) {}

//------------------------------------------------------------------------------
CommandSetWindowView::~CommandSetWindowView() {}

//------------------------------------------------------------------------------
// virtual
void CommandSetWindowView::Perform(int identifier, OBSData& data) {
  UNUSED_PARAMETER(identifier);
  __super::obs_->SetWindowView(data);
}
