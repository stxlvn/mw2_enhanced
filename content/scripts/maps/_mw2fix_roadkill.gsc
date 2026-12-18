// Fixes of the game's own bugs in Team Player (maps/roadkill_code.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*. Lockstep: only server state is read (entities, seats, player eye and angles).
#include common_scripts\utility;
#include maps\_utility;

// roadkill_code::trigger_handles_guys_running_up_stairs_to_get_in_vehicles(): the trigger at the top of the riverbank stairs gives
// the next convoy seat to any live AI that touches it. Dunn (player_humvee_passenger_spawner) waits beside it and boards the player's
// Humvee on his own (guy_gets_in_player_humvee); with a convoy seat as well he got two vehicle loads at once, or was deleted with the
// spare seats at "player_gets_in". Shepherd has his own exit (shepherd_roams_battlefield). Neither takes a convoy seat.
may_take_convoy_seat( guy )
{
	if ( !IsAlive( guy ) )
		return false;
	if ( IsDefined( level.dunn ) && guy == level.dunn )
		return false;
	if ( IsDefined( level.shepherd ) && guy == level.shepherd )
		return false;
	return true;
}

// roadkill_code::chair_waits_for_close(): the glowing seat boards whoever comes within 80 units of it, and nothing asked whether he
// was alive. Its loop runs while every player is alive: a dead player fails the mission (in co-op too).
players_alive()
{
	foreach ( player in level.players )
		if ( !IsAlive( player ) )
			return false;
	return true;
}

// roadkill_code::ambush_ally_spawner_think(): at "shepherd_moves_out" each soldier outside the school runs to the Humvee closest to him,
// and the Humvees leave once the last one is back from guy_runtovehicle_load(). That call returns at once, the man not aboard, when the
// Humvee has no free seat (_vehicle_aianim::guy_runtovehicle, "nothing available"); four of the six stand nearest the same four-seat
// Humvee, so one more pushed toward it was left behind (often Shepherd). The man takes the game's Humvee when it has a free seat, else the
// closest one that has; the count waits until he is really in (at most five tries, then as before).
ambush_ally_boards( vehicle )
{
	for ( tries = 0; tries < 5; tries++ )
	{
		if ( !has_free_seat( vehicle ) )
			vehicle = closest_with_free_seat( self.origin, level.ambushed_hummers );
		if ( !isdefined( vehicle ) )
			return;// every seat is taken: counted as aboard, as before
		guy_runtovehicle_load( self, vehicle );
		if ( IsDefined( self.ridingvehicle ) )
			return;
		vehicle = undefined;
		wait( 0.05 );
	}
}

has_free_seat( vehicle )
{
	if ( !isdefined( vehicle ) || !isdefined( vehicle.usedpositions ) )
		return false;
	foreach ( used in vehicle.usedpositions )
		if ( !used )
			return true;
	return false;
}

closest_with_free_seat( org, vehicles )
{
	best = undefined;
	best_dist = 0;
	foreach ( vehicle in vehicles )
	{
		if ( !has_free_seat( vehicle ) )
			continue;
		dist = DistanceSquared( org, vehicle.origin );
		if ( !isdefined( best ) || dist < best_dist )
		{
			best = vehicle;
			best_dist = dist;
		}
	}
	return best;
}
