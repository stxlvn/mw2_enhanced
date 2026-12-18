// Fixes of the game's own bugs in Contingency (maps/contingency.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*.
#include common_scripts\utility;

// contingency::dialog_second_uav_in_position(): "The second UAV is almost in position" only when there is a second one. The SAM
// shoots the first Predator down only if both mobile SAMs are still alive when Price hands it over (flag first_uav_destroyed),
// and spawn_second_uav() makes a new one only then; the start point "base" skips the ridge and spawns the second one itself.
second_uav_line()
{
	return flag( "first_uav_destroyed" ) || level.start_point == "base";
}
