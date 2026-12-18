// Fixes of the game's own bugs in The Gulag (maps/gulag.gsc.fix.patch, maps/gulag_ending_code.gsc.fix.patch). Loaded in every
// session, single player too: nothing here may use maps\_mw2coop*.
#include maps\_utility;
#include common_scripts\utility;

// The cell block, from the way in to the rappel (started from gulag.gsc main). Heights from the map's own nodes and triggers
// inside x -3800..-1600, y -1700..500: the catwalk tier z 1438-1489 (the story's triggers player_nears_cell_door1..4), the
// armory floor 1245-1290 (reached by one drop near x -2426 y -218, a one-way traverse for the AI as well), two lower floors
// 900-940 and 1040-1090 with no trigger of the story, the night-vision hall 650-760 (reached by the rappel: "bypass the lower
// floors by rappelling out that window"). Nothing leads back up from a lower floor, and the story waits for the triggers up there
// or for the rappel itself (gulag_rappel: flag_wait "cellblock_player_starts_rappel", which holds the hall blast, the bathroom
// and the breach to Price's cell). So:
// - a player below the floor the story is on (under the catwalk until door 4 or the armory is open, under the armory floor
//   after) is put back where he stood on it a second or two before;
// - Soap below that floor (knocked off) is put back at his goal, or where he last stood up there, once no player looks.
// It ends when the first player takes the rope.
cellblock_fall_guard()
{
	switch ( level.start_point )
	{
		case "rappel":
		case "tunnel":
		case "bathroom":
		case "rescue":
		case "run":
		case "cafe":
		case "evac":
			return;
	}
	level endon( "cellblock_player_starts_rappel" );
	tick = 0;
	for ( ;; )
	{
		wait 0.05;
		tick++;
		story_floor = 1380;	// under the catwalk tier
		if ( flag_on( "player_nears_cell_door4" ) || flag_on( "pre_armory_open" ) )
			story_floor = 1150;	// under the armory floor
		foreach ( player in level.players )
			player_fall_check( player, story_floor, tick % 20 == 0 );
		soap_fall_check( story_floor );
	}
}

flag_on( name )
{
	return isdefined( level.flag[ name ] ) && level.flag[ name ];
}

in_cellblock( org )
{
	return org[ 0 ] > -3800 && org[ 0 ] < -1600 && org[ 1 ] > -1700 && org[ 1 ] < 500;
}

// the drop from the catwalk to the armory floor and the rope's place
on_armory_way_down( org )
{
	return org[ 0 ] > -2560 && org[ 0 ] < -2200 && org[ 1 ] > -340 && org[ 1 ] < 120;
}

// safe: the spot he stood on a second or two ago (promoted from pending once a second), so not the edge he fell from
player_fall_check( player, story_floor, promote )
{
	if ( !IsAlive( player ) || player IsLinked() || !in_cellblock( player.origin ) )
		return;
	if ( player.origin[ 2 ] >= story_floor || on_armory_way_down( player.origin ) )
	{
		if ( promote && isdefined( player.mw2fix_gulag_pending ) )
			player.mw2fix_gulag_safe = player.mw2fix_gulag_pending;
		if ( promote && player.origin[ 2 ] >= story_floor + 40 && player IsOnGround() )
			player.mw2fix_gulag_pending = player.origin;
		return;
	}
	spot = player.mw2fix_gulag_safe;
	if ( !isdefined( spot ) || spot[ 2 ] < story_floor )
		spot = player.mw2fix_gulag_pending;
	if ( !isdefined( spot ) || spot[ 2 ] < story_floor )
		return;
	println( "gulag fix: a player under the floor of the story at " + player.origin + ", put back at " + spot );
	player SetOrigin( spot );
}

seen_by_a_player( org )
{
	foreach ( player in level.players )
		if ( IsAlive( player ) && within_fov( player GetEye(), player GetPlayerAngles(), org, 0.5 ) )	// a 120 degree cone
			return true;
	return false;
}

soap_fall_check( story_floor )
{
	soap = level.soap;
	if ( isdefined( level.mw2fix_gulag_soap_done ) || !isdefined( soap ) || !IsAlive( soap ) )
		return;
	if ( isdefined( soap.rappelling ) )
	{
		level.mw2fix_gulag_soap_done = true;	// gulag_code::hero_rappels: down the rope before the players
		return;
	}
	if ( !in_cellblock( soap.origin ) )
		return;
	if ( soap.origin[ 2 ] >= story_floor || on_armory_way_down( soap.origin ) )
	{
		if ( soap.origin[ 2 ] >= story_floor + 40 )
			soap.mw2fix_gulag_safe = soap.origin;
		return;
	}
	dest = soap.mw2fix_gulag_safe;
	if ( isdefined( soap.goalpos ) && soap.goalpos[ 2 ] >= story_floor )
		dest = soap.goalpos;
	if ( !isdefined( dest ) || dest[ 2 ] < story_floor )
		return;
	if ( seen_by_a_player( soap.origin + ( 0, 0, 40 ) ) || seen_by_a_player( dest + ( 0, 0, 40 ) ) )
		return;
	println( "gulag fix: Soap under the floor of the story at " + soap.origin + ", put back at " + dest );
	soap ForceTeleport( dest, soap.angles );
}

// gulag_ending_code.gsc::stumble_trigger_think(): the cafeteria cave-in lowers every player's weapon and lays him prone
// (setstance). A riot shield in hand blocks prone (the engine's hint CGAME_PRONE_BLOCKED_WEAPON, "cannot go prone"), so he
// stayed up. The shield is put away first: another primary in hand at once, or the shield taken as gulag_code::drop_riotshield
// does before the night-vision hallway blast.
shield_off_before_fall()
{
	foreach ( player in level.players )
	{
		if ( !IsAlive( player ) || player GetCurrentWeapon() != "riotshield" )
			continue;
		other = undefined;
		foreach ( weapon in player GetWeaponsListPrimaries() )
		{
			if ( weapon != "riotshield" )
			{
				other = weapon;
				break;
			}
		}
		if ( isdefined( other ) )
			player SwitchToWeaponImmediate( other );
		else
			player TakeWeapon( "riotshield" );
	}
}
