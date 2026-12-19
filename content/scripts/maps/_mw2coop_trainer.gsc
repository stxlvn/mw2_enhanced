// mw2coop: S.S.D.D. (trainer) for two players. Called from the patch of maps/trainer.gsc; names
// only the common scripts (it is loaded with the trainer zone alone).
//
// Weapons on the range (owner, 2026-10-21): each player takes his own, as he would alone. In
// COD-MOD one player could take the rifle off the table and the other could not; mw2coop first
// handed the taken weapon to both. Now another weapon of the same kind lies in its place until
// every player has taken one, and the level goes on once both have them.
#include common_scripts\utility;
#include maps\_utility;

// The weapon lying on the table (targetname) is taken by one player: another lies in its place,
// glowing and with the same parts hidden, until every player has that weapon.
own_pickup( targetname, weapon, hidden_parts )
{
	level endon( "mw2coop_level_end" );
	item = GetEnt( targetname, "targetname" );
	if ( !isdefined( item ) )
		return;
	if ( !isdefined( level.mw2coop_pickups ) )
		level.mw2coop_pickups = [];
	level.mw2coop_pickups[ targetname ] = item;
	classname = item.classname;
	model = item.model;	// before the level makes it glow (glow() puts "_obj" on the model)
	origin = item.origin;
	angles = item.angles;
	if ( !isdefined( level.mw2coop_pickup_spots ) )
		level.mw2coop_pickup_spots = [];
	level.mw2coop_pickup_spots[ targetname ] = origin;
	respawns = 0;
	for ( ;; )
	{
		wait 0.05;
		if ( isdefined( item ) )
		{
			// whoever has one already would pick the new one up as ammo at once (QA: it was gone
			// within a second, and player 2's place in the bay is by the table): the range's
			// ammo is endless anyway (never_run_out_of_ammo), so his is kept full while it lies
			// there, and a player with full ammo cannot take it
			if ( respawns > 0 )
				foreach ( player in level.players )
					if ( player HasWeapon( weapon ) && Distance( player.origin, origin ) < 128 )
						player GiveMaxAmmo( weapon );
			continue;
		}
		if ( everyone_has( weapon ) )
			break;
		foreach ( player in level.players )
			if ( player HasWeapon( weapon ) )
				player GiveMaxAmmo( weapon );
		item = Spawn( classname, origin, 1 );	// suspended: it stays on the table
		item.angles = angles;
		item ItemWeaponSetAmmo( 999, 999 );
		respawns++;
		// a spawned weapon has no model name yet: glow() alone made it "_obj", nothing to see
		// (owner took the rifle in the QA run: no second one on the table)
		item SetModel( model );
		item glow();
		if ( isdefined( hidden_parts ) )
			foreach ( part in hidden_parts )
				item HidePart( part );
		level.mw2coop_pickups[ targetname ] = item;
		maps\_mw2coop::state( "trainer: another " + weapon + " on the table (" + respawns + ")" );
	}
	level.mw2coop_pickups[ targetname ] = undefined;
}

// Where firing_range_hip_and_ads() points "pick up a rifle from the table": the level's rifle there (ent, getEnt "range_rifle" script_noteworthy), or, once a
// player has taken that one, the place on the table where the other one lies (own_pickup). Player 2 standing by the table in the sandbag bay takes the rifle
// the moment he touches it with empty hands; when that happened before Foley asks for it, the objective got no entity: setObjectiveState failed on its
// origin (SCRIPT ERROR maps/trainer::setobjectivestate +0x24, in test runs and a player's log) and the objective was added with no place on the table.
// (The drill itself went on: QA pickupsearly before the fix, 2026-12-19.)
table_spot( targetname, ent )
{
	if ( isdefined( ent ) )
		return ent;
	spot = SpawnStruct();
	if ( isdefined( level.mw2coop_pickup_spots ) && isdefined( level.mw2coop_pickup_spots[ targetname ] ) )
		spot.origin = level.mw2coop_pickup_spots[ targetname ];
	else
		spot.origin = level.player.origin;
	return spot;
}

// The parts firing_range_hip_and_ads() hides on the rifle on the table.
rifle_hidden_parts()
{
	return strtok( "TAG_THERMAL_SCOPE TAG_ACOG_2 TAG_EOTECH TAG_HEARTBEAT TAG_M203 TAG_RED_DOT TAG_SHOTGUN TAG_SILENCER", " " );
}

everyone_has( weapon )
{
	foreach ( player in level.players )
		if ( !player HasWeapon( weapon ) )
			return false;
	return true;
}

// The drill waits until every player has at least count frag grenades.
everyone_has_frags( count )
{
	foreach ( player in level.players )
		if ( player GetWeaponAmmoStock( "fraggrenade" ) < count )
			return false;
	return true;
}

// The firing range's start (player_start_range) is one man's place in the sandbag bay. In co-op
// both stand where COD-MOD put its two players (owner, 2026-10-22: "in COD-MOD both stand
// right"): one on the start, the other 67 units left of it and 36 forward, by the bags
// (COD-MOD trainer.gsc firing_range_init(): -2515.2 5190.2). Player 1 takes the left place and
// player 2 the start (owner, 2026-10-21: host left, player 2 right). The bay's back wall is not
// square to the start, and a place 48 units left on the start's line was inside it: the player
// could not walk (QA buttons, real Forward presses). After the level start's regroup
// (maps\_mw2coop::regroup_after_start), which would otherwise move player 2 again.
range_place_1( start )
{
	return ( -2515.2, 5190.2, start.origin[ 2 ] );
}

range_places( start )
{
	if ( !isdefined( level.player2 ) )
		return;
	level endon( "mw2coop_level_end" );
	while ( !flag_exist( "mw2coop_regrouped" ) )
		wait 0.05;
	flag_wait( "mw2coop_regrouped" );
	level.player SetOrigin( on_floor( range_place_1( start ) ) );
	level.player SetPlayerAngles( start.angles );
	level.player2 SetOrigin( on_floor( start.origin ) );
	level.player2 SetPlayerAngles( start.angles );
	maps\_mw2coop::state( "trainer: both in the sandbag bay at the range" );
}

on_floor( at )
{
	return PlayerPhysicsTrace( at + ( 0, 0, 48 ), at - ( 0, 0, 96 ) );
}

// --------------------------------------------------------------------------------------------
// The obstacle course (owner's playtest, 2026-10-23: the gate closed with player 2 still on the
// course and he was locked in). Its gates and the blocker at the end go by flag triggers, which
// either player sets: the first one past them closed them on the other.

course_coop()
{
	return maps\_mw2coop::is_campaign_coop() && isdefined( level.player2 );
}

// The triggers that set a flag (script_flag). GetEntArray( flag, "script_flag" ) finds none in this
// engine, so they are picked from the flag-setting trigger classes by their field.
course_triggers( flag_name )
{
	trigs = [];
	found = GetEntArray( "trigger_multiple_flag_set_touching", "classname" );
	found = array_combine( found, GetEntArray( "trigger_multiple_flag_set", "classname" ) );
	found = array_combine( found, GetEntArray( "trigger_multiple", "classname" ) );
	found = array_combine( found, GetEntArray( "trigger_radius", "classname" ) );
	foreach ( trig in found )
		if ( isdefined( trig.script_flag ) && trig.script_flag == flag_name )
			trigs[ trigs.size ] = trig;
	return trigs;
}

// course_loop_think(), right after the flag of a trigger (script_flag flag_name) is set: waits
// until every player still up has gone through that trigger (the first did, setting it).
both_past( flag_name )
{
	// door_close() calls this after its "if ( isdefined( sFlagToWaitFor ) ) flag_wait(...)", which has no braces: a door without a flag came here
	// with none, and comparing every trigger's flag with undefined was a script error for each (night tour 2026-11-18, Training: 50 a run)
	if ( !isdefined( flag_name ) || !course_coop() )
		return;
	trigs = course_triggers( flag_name );
	if ( !trigs.size )
	{
		maps\_mw2coop::state( "trainer: no trigger for " + flag_name + ", not waiting for both" );
		return;
	}
	maps\_mw2coop::state( "trainer: " + flag_name + " set, waiting for both players to be through" );
	foreach ( player in level.players )
		player.mw2coop_past = false;
	for ( ;; )
	{
		waiting = false;
		foreach ( player in level.players )
		{
			if ( !IsAlive( player ) || maps\_mw2coop::is_downed( player ) || player.mw2coop_past )
				continue;
			foreach ( trig in trigs )
				if ( player IsTouching( trig ) )
					player.mw2coop_past = true;
			if ( !player.mw2coop_past )
				waiting = true;
		}
		if ( !waiting )
		{
			maps\_mw2coop::state( "trainer: both players through " + flag_name );
			return;
		}
		wait 0.05;
	}
}

// player_sprint_monitor(): a sprint to the exit counts for whichever player runs it.
someone_sprinting( sprint_volume )
{
	foreach ( player in level.players )
	{
		if ( !course_coop() && player != level.player )
			continue;
		vel = player GetVelocity();
		if ( Distance( ( vel[ 0 ], vel[ 1 ], 0 ), ( 0, 0, 0 ) ) > 250 && player IsTouching( sprint_volume ) )
			return true;
	}
	return false;
}
