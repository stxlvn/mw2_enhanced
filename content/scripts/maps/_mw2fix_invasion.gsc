// Fixes of the game's own bugs in Wolverines! (maps/invasion.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*.
#include common_scripts\utility;
#include maps\_utility;

// invasion.gsc::player_enters_convoy_humvee(): the player sits in the convoy Humvee.
player_boarded()
{
	level.mw2fix_player_boarded = true;
	level notify( "mw2fix_player_boarded" );
}

// invasion.gsc::handler_convoy(), before nextmission(): wait until the player has boarded (the objective marker stays on the
// Humvee), Raptor calls him every 15 s; after 120 s the level ends as the game did, so an unreachable seat never holds it.
wait_player_boarded()
{
	if ( isdefined( level.mw2fix_player_boarded ) || !isdefined( level.convoy ) )
		return;
	thread boarding_nags();
	level waittill_notify_or_timeout( "mw2fix_player_boarded", 120 );
	level notify( "mw2fix_boarding_wait_over" );
}

boarding_nags()
{
	level endon( "mw2fix_player_boarded" );
	level endon( "mw2fix_boarding_wait_over" );
	for ( ;; )
	{
		wait 15;
		// The convoy's here! Everyone on me! We're getting the hell outta here! Let's go, let's go!!
		radio_dialogue( "inv_six_convoyshere" );
	}
}
