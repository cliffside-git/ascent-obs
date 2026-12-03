#ifndef ASCENTOBS_OBS_CONTROL_COMMAND_SET_WINDOW_VIEW_H_
#define ASCENTOBS_OBS_CONTROL_COMMAND_SET_WINDOW_VIEW_H_

#include <obs.hpp>

#include "obs_control/commands/command.h"

namespace obs_control {
class OBS;

// SET_WINDOW_VIEW: crop, BRB and game sound of a running window capture
// (settings::ParseWindowView)
class CommandSetWindowView : public Command {
public:
  CommandSetWindowView(OBS* obs, OBSControlCommunications* communications);
  virtual ~CommandSetWindowView();

public:
  virtual void Perform(int identifier, OBSData& data);
};

}; // namespace obs_control

#endif // ASCENTOBS_OBS_CONTROL_COMMAND_SET_WINDOW_VIEW_H_
