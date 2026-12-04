#ifndef ASCENTOBS_OBS_CONTROL_COMMAND_SWAP_TO_FOLLOW_WINDOW_H_
#define ASCENTOBS_OBS_CONTROL_COMMAND_SWAP_TO_FOLLOW_WINDOW_H_

#include <obs.hpp>

#include "obs_control/commands/command.h"

namespace obs_control {
class OBS;

// SWAP_TO_FOLLOW_WINDOW: a running window capture moves to a follow-window
// monitor source in the same output (settings::DecideSourceSwap)
class CommandSwapToFollowWindow : public Command {
public:
  CommandSwapToFollowWindow(OBS* obs, OBSControlCommunications* communications);
  virtual ~CommandSwapToFollowWindow();

public:
  virtual void Perform(int identifier, OBSData& data);
};

}; // namespace obs_control

#endif // ASCENTOBS_OBS_CONTROL_COMMAND_SWAP_TO_FOLLOW_WINDOW_H_
