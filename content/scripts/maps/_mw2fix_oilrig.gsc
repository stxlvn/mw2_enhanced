// Fixes of the game's own bugs in The Only Easy Day... Was Yesterday (maps/oilrig.gsc.fix.patch). Loaded in every session,
// single player too: nothing here may use maps\_mw2coop*.
#include maps\_utility;

// oilrig.gsc::ambush_c4_triggered(), for each AI touching the upper room when the C4 on the bodies goes off (after the original
// stopped its magic bullet shield): true when it was a hostage still lying in the room, or the breach's SEAL holding one down
// (level.manhandler, which the walk-off removes too), now removed from the level as the game removes them after their walk-off, instead of killed with the
// player as the attacker (_slowmo_breach::hostage_mission_fail: "You killed a hostage"). They were still there because
// hostage_manhandle_sequence() takes them out only once no player has the first of them in view, with no time limit. That
// thread is ended here (it would read the removed hostage next), and the two SEALs waiting on the scaffolding to walk them off
// are removed once no player sees them, as play_anim_and_delete would have done after the walk.
hostage_left_in_blast( guy )
{
	if ( !isdefined( guy ) )
		return false;
	hostage = isdefined( guy.team ) && guy.team == "neutral";
	if ( !hostage && !( isdefined( level.manhandler ) && guy == level.manhandler ) )
		return false;
	if ( hostage && !isdefined( level.mw2fix_oilrig_walk_ended ) )
	{
		level.mw2fix_oilrig_walk_ended = true;
		level notify( "mw2fix_oilrig_hostages_led_out" );
		for ( i = 0; i < 2; i++ )	// aWalkActors[ 0 ], aRunActors[ 0 ]
			if ( isdefined( level.team2 ) && isdefined( level.team2[ i ] ) )
				level.team2[ i ] thread escort_leave_unseen();
	}
	println( "oilrig fix: a " + guy.team + " AI left in the C4 room removed instead of killed by the blast" );
	guy delete();
	return true;
}

escort_leave_unseen()
{
	self endon( "death" );
	if ( !IsAlive( self ) || ( isdefined( level.squad ) && is_in_array( level.squad, self ) ) )
		return;
	for ( ;; )
	{
		wait 0.5;
		seen = false;
		foreach ( player in level.players )
			if ( within_fov( player GetEye(), player GetPlayerAngles(), self.origin + ( 0, 0, 40 ), 0.5 ) )
				seen = true;
		if ( !seen )
			break;
	}
	if ( isdefined( self.magic_bullet_shield ) )
		self stop_magic_bullet_shield();
	self delete();
}
