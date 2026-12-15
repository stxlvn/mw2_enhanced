// The looks add-on's fitting room (owner, 2026-12-15: "the fitting room in the level", "at the start of the mission"; as in Cheato's video of the console
// co-op: each player stands before his own character, a menu at the left, and the character changes as the list moves).
//
// Only with the add-on (mw2coop\looks\catalog.txt): the DLL (src/looks.c) then sets
//   mw2coop_looks_n      "<heads> <bodies>": the lengths of the two lists, each list's 0 the mission's own;
//   mw2coop_looks_saved  "<head 1> <body 1> <head 2> <body 2>": the split screen's last choice (indexes; a network game starts from the mission's own).
// Without it both are empty and nothing here runs.
// Each player's choice is in mw2coop_looks_p1 / p2, "<head> <body> <row> <state>" (state 0 playing, 1 choosing, 2 ready): this script publishes where
// it starts, and while the room is open the DLL moves it with the players' own buttons (src/looks.c, room_tick: in the game frame, from the commands
// the server got). The DLL dresses the players' own copies of their co-op models in it (mw2coop_look_b0 ...: src/transplant.c) and writes the menu's
// rows (the strings MW2COOP_LOOKS_ROW_H1 ... as the hud elements below draw them).
//
// The mission waits for the room (owner, 2026-12-15: "in that mod the scripts do not start until the fitting room is over"): the title (maps\_introscreen
// patch: intro_wait) starts once it has closed, and while it is open the DLL holds the level: the script time stands (no waiting thread of the level
// goes on) and no entity but the players thinks or animates (the AI, vehicles, movers). The players stand at a quiet place away from the AI meanwhile
// ("move the bodies to another place for the fitting") and go back to where they were.
#include common_scripts\utility;
#include maps\_utility;

#using_animtree( "multiplayer" );

// The add-on works in the split screen only. A network game: the level would be held on both PCs only if both run it, and the 32-bit build has none
// (src/looks.c is 64-bit only), so a 64-bit PC with it and a 32-bit partner would run different scripts from the first frame (the copies precached on
// one PC only). There both PCs leave it out and wear the mission's own models, the same with or without it.
active()
{
	return maps\_mw2coop::is_campaign_coop() && GetDvar( "mw2coop_looks_n" ) != "";
}

// maps\_mw2coop::set_bodies: the models a player wears. With the add-on, his own copies of the level's co-op body and head (made by the DLL at their
// precache), which the fitting room dresses.
player_models( n, models )
{
	if ( !active() )
		return models;
	if ( !flag_exist( "mw2coop_looks_done" ) )
		flag_init( "mw2coop_looks_done" );	// (the room is over or will not open: the mission's title waits for it)
	PrecacheModel( "tag_origin" );	// (the anchor that holds a player in the room)
	PrecacheShader( "black" );	// (the menu's backing)
	body = "mw2coop_look_b" + n;
	head = "mw2coop_look_h" + n;
	SetDvar( body, models[ 0 ] );
	SetDvar( head, models[ 1 ] );
	copies = [];
	copies[ 0 ] = body;
	copies[ 1 ] = head;
	return copies;
}

// maps\_introscreen patch (introscreen_delay, after its two frame ends): the mission's title, and the level's intro with it, waits for the fitting room.
intro_wait()
{
	if ( flag_exist( "mw2coop_looks_done" ) )
		flag_wait( "mw2coop_looks_done" );
}

// maps\_mw2coop::main, after set_bodies: the saved choice is worn from the level's start; the fitting room opens at the mission's start.
room()
{
	if ( !active() )
		return;
	level endon( "mw2coop_level_end" );
	if ( !flag_exist( "mw2coop_looks_done" ) )	// (player_models made it: a level whose players keep the level's own models has no copies to dress)
	{
		maps\_mw2coop::state( "looks: the fitting room is left out: the players wear the level's own models here" );
		return;
	}
	SetDvar( "mw2coop_looks_hold", "0" );
	counts = StrTok( GetDvar( "mw2coop_looks_n" ), " " );
	if ( counts.size < 2 )
	{
		flag_set( "mw2coop_looks_done" );
		return;
	}
	level.mw2coop_looks_count = [];
	level.mw2coop_looks_count[ 0 ] = int( counts[ 0 ] );	// heads
	level.mw2coop_looks_count[ 1 ] = int( counts[ 1 ] );	// bodies
	// one PC, both players: its last choice (IsSplitScreen() is true in the native split screen: src/native.c; the dvar mw2coop_native_split is not one
	// co-op scripts may read)
	// a network game: each PC keeps its own last choice, which the two PCs would read apart; both begin at the mission's own
	saved = [];
	if ( IsSplitScreen() )
		saved = StrTok( GetDvar( "mw2coop_looks_saved" ), " " );
	foreach ( n, p in level.players )
	{
		p.mw2coop_look = [];
		for ( row = 0; row < 2; row++ )
		{
			v = 0;
			if ( saved.size > n * 2 + row )
				v = int( saved[ n * 2 + row ] );
			if ( v < 0 || v >= level.mw2coop_looks_count[ row ] )
				v = 0;
			p.mw2coop_look[ row ] = v;
		}
		p.mw2coop_look_row = 0;
		p.mw2coop_look_state = 0;
		p publish( n );
	}
	if ( GetDvar( "mw2coop_looks_room" ) == "0" )	// (QA: the saved choice only)
	{
		flag_set( "mw2coop_looks_done" );
		return;
	}
	start_wait();
	why = "";
	if ( !is_default_start() )
		why = "the mission starts at " + level.start_point + " (a restart or a continued campaign: the choice stays)";
	else if ( GetDvar( "mw2coop_looks_opened" ) == level.script )	// (the DLL empties it when a level is loaded anew)
		why = "the mission restarted without a load (the choice stays)";
	if ( !isdefined( level.player2 ) || level.players.size < 2 )
		why = "the level brings player 2 in itself";	// (Ending: the knife fight wakes him up)
	foreach ( p in level.players )
		if ( p IsLinked() )
			why = "a player is linked at the start (a vehicle or a scene)";
	if ( isdefined( level.underwater ) && level.underwater )	// (Oil Rig: the swim to the submarine under the level's own black screen, which stood over the room: QA 2026-12-15)
		why = "the mission starts with a scene under water";
	if ( why != "" )
	{
		level.mw2coop_looks_why = why;	// (QA: maps\_mw2coop::state keeps only the last line of 250 ms, and Ending's knife fight wrote over this one)
		maps\_mw2coop::state( "looks: the fitting room is left out: " + why );
		flag_set( "mw2coop_looks_done" );
		return;
	}

	level.mw2coop_no_follow_was = level.mw2coop_no_follow;
	level.mw2coop_no_follow = true;	// (maps\_mw2coop::follow_leader_teleports: both players move, and back)
	place = quiet_place();
	moved = triggers_off();	// (after the search, which takes a few frames: the triggers where the players stand go only when they do)
	level.mw2coop_looks_moved = moved;
	// a vision the level's intro set (No Russian's elevator: airport_green, QA 2026-12-15) tints the room: the level's own while it is open (the dvar that
	// maps\_utility::set_vision_set keeps is made readable by control.c)
	// (the split screen only: in a network game the dvar can hold another level's vision on one PC)
	vision_was = "";
	if ( IsSplitScreen() )
		vision_was = GetDvar( "vision_set_current" );
	if ( vision_was != "" && vision_was != level.script )
		VisionSetNaked( level.script, 0 );
	foreach ( n, p in level.players )
		p enter( n, place );
	SetDvar( "mw2coop_split_view", "1" );	// (a slam zoom level shows one picture until its intro, which comes after the room)
	wait 0.25;	// the clients have the room's characters and its menu
	level.mw2coop_looks_open_at = level.players[ 0 ].origin;	// (QA)
	maps\_mw2coop::state( "looks: the fitting room opens at " + place.origin + " (" + place.why + "), " + moved + " triggers out of the way, the level held" );
	level.mw2coop_looks_open = true;
	level.mw2coop_looks_title_was = ( flag_exist( "introscreen_complete" ) && flag( "introscreen_complete" ) ) || ( isdefined( level.mw2coop_intro_black ) && level.mw2coop_intro_black );	// (QA)
	// the DLL holds the level from the end of this frame until both are ready, and the script time stands meanwhile: the first wait may end in the
	// hold's first frame (a thread of the time it stands at), the second only after the hold. So the room closes a frame or two after the hold, the same
	// frame on both PCs of a network game: the DLL's own "set mw2coop_looks_hold 0" goes through the console's buffer, which one PC can run a frame later
	// than the other, so a loop reading it could part the two games
	SetDvar( "mw2coop_looks_hold", "1" );
	wait 0.05;
	wait 0.05;
	SetDvar( "mw2coop_looks_hold", "0" );
	level.mw2coop_looks_open = false;
	foreach ( n, p in level.players )
		p leave( n );
	if ( vision_was != "" && vision_was != level.script )
		VisionSetNaked( vision_was, 0 );
	triggers_on();
	SetDvar( "mw2coop_looks_opened", level.script );
	if ( maps\_mw2coop::flying_intro_level() )
		SetDvar( "mw2coop_split_view", "0" );	// (its slam zoom is player 1's view alone: maps\_mw2coop::split_view_gate splits it again after)
	wait 0.1;
	level.mw2coop_looks_back_off = Distance( level.players[ 0 ].origin, level.players[ 0 ].mw2coop_room_from );	// (QA: before the level's intro, which may move him)
	level.mw2coop_no_follow = level.mw2coop_no_follow_was;
	maps\_mw2coop::state( "looks: the fitting room closed: player 1 " + GetDvar( "mw2coop_looks_p1" ) + ", player 2 " + GetDvar( "mw2coop_looks_p2" ) );
	flag_set( "mw2coop_looks_done" );
}

// both players are in the level and placed (the regroup beside player 1), the start point is known
start_wait()
{
	if ( flag_exist( "mw2coop_regrouped" ) )
		flag_wait( "mw2coop_regrouped" );
	wait 0.1;
}

publish( n )
{
	SetDvar( "mw2coop_looks_p" + ( n + 1 ), self.mw2coop_look[ 0 ] + " " + self.mw2coop_look[ 1 ] + " " + self.mw2coop_look_row + " " + self.mw2coop_look_state );
}

// self: a player. Into the room: his place in it, his character before him, held there (linked to an anchor with no room to turn: the DLL reads his
// sticks and keys from the commands the server gets, which a frozen player would not send), no weapons, nobody sees him, and the menu.
enter( n, place )
{
	self.mw2coop_room_from = self.origin;
	self.mw2coop_room_angles = self GetPlayerAngles();
	self.mw2coop_room_god = maps\_mw2coop::god_mode_on();
	self DisableWeapons();
	if ( !self.mw2coop_room_god )
		self EnableInvulnerability();
	self.ignoreme = true;
	spot = self.origin;
	yaw = place.yaw;
	if ( isdefined( place.spots[ n ] ) )
		spot = place.spots[ n ];
	self SetOrigin( spot );
	self.mw2coop_room_anchor = Spawn( "script_model", spot );
	self.mw2coop_room_anchor SetModel( "tag_origin" );
	self.mw2coop_room_anchor.angles = ( 0, yaw, 0 );
	self SetPlayerAngles( ( 6, yaw, 0 ) );
	// a player the level laid down with standing and crouching both taken away (Just Like Old Times' start, af_caves intro_player) cannot be linked:
	// engine error "All stances (standing & crouching) disallowed for linked player" and the level ended at its start (QA 2026-12-15). He may crouch
	// while the room is open; leaving, he lies down again as the level wants (the level gives the stances back itself when its intro is over)
	self.mw2coop_room_prone = self GetStance() == "prone";
	if ( self.mw2coop_room_prone )
		self AllowCrouch( true );
	self PlayerLinkToDelta( self.mw2coop_room_anchor, "tag_origin", 1, 0, 0, 0, 0 );
	m = Spawn( "script_model", place.mannequins[ n ] );
	m.angles = ( 0, yaw + 180, 0 );
	models = [];
	models[ 0 ] = self.mw2coop_body;
	models[ 1 ] = self.mw2coop_head;
	m maps\_mw2coop_bodies::mannequin( models );
	self.mw2coop_room_mannequin = m;
	self.mw2coop_room_hud = self menu_hud( n );
	self.mw2coop_look_state = 1;
	self publish( n );
}

// self: a player. Out of the room, back where he stood, as he was.
leave( n )
{
	foreach ( h in self.mw2coop_room_hud )
		h Destroy();
	self.mw2coop_room_mannequin Delete();
	self Unlink();
	self.mw2coop_room_anchor Delete();
	self SetOrigin( self.mw2coop_room_from );
	self SetPlayerAngles( self.mw2coop_room_angles );
	if ( self.mw2coop_room_prone )
	{
		self AllowCrouch( false );
		self SetStance( "prone" );
	}
	self.mw2coop_look_state = 0;
	self.ignoreme = false;
	if ( !self.mw2coop_room_god )
		self DisableInvulnerability();
	self EnableWeapons();
}

// Where the room stands: the nearest path node (within 2500 units of player 1, no higher or lower than 400) at least 700 units from every AI, outside
// every trigger, with flat ground for the players side by side and for their characters 110 units before them and nothing between; with none that far
// from the AI the one farthest from them (at least 300). Else the players stay where they are, side by side as they stand.
quiet_place()
{
	p1 = level.players[ 0 ];
	ai = GetAIArray();
	items = [];	// (a weapon on the ground: the ready key is Use, which would pick it up)
	foreach ( e in GetEntArray() )
		if ( isdefined( e.classname ) && GetSubStr( e.classname, 0, 7 ) == "weapon_" )
			items[ items.size ] = e.origin;
	nodes = GetNodesInRadius( p1.origin, 2500, 0, 400, "path" );
	far = [];
	far_d = [];
	for ( i = 0; i < nodes.size; i++ )
	{
		if ( i % 100 == 99 )
			wait 0.05;
		o = nodes[ i ].origin;
		near = 1000000000;
		foreach ( a in ai )
		{
			d = DistanceSquared( a.origin, o );
			if ( d < near )
				near = d;
		}
		if ( near < 300 * 300 )
			continue;
		far[ far.size ] = o;
		far_d[ far_d.size ] = near;
	}
	// nearest to player 1 first among those 700 away, then the farthest from the AI
	order = [];
	for ( pass = 0; pass < 2; pass++ )
	{
		picked = [];
		for ( k = 0; k < far.size && k < 40; k++ )
		{
			if ( k % 4 == 3 )
				wait 0.05;
			best = -1;
			for ( i = 0; i < far.size; i++ )
			{
				if ( isdefined( picked[ i ] ) || ( pass == 0 ) != ( far_d[ i ] >= 700 * 700 ) )
					continue;
				if ( pass == 0 )
					better = best < 0 || DistanceSquared( far[ i ], p1.origin ) < DistanceSquared( far[ best ], p1.origin );
				else
					better = best < 0 || far_d[ i ] > far_d[ best ];
				if ( better )
					best = i;
			}
			if ( best < 0 )
				break;
			picked[ best ] = true;
			order[ order.size ] = best;
		}
	}
	tried = 0;
	level.mw2coop_looks_misfit = [];	// why the places tried did not fit
	foreach ( i in order )
	{
		for ( y = 0; y < 360; y += 45 )
		{
			place = layout( far[ i ], y );
			tried++;
			if ( tried % 16 == 15 )
				wait 0.05;
			if ( !isdefined( place ) || near_item( place.spots, items ) )
				continue;
			place.why = "a path node " + int( Distance( far[ i ], p1.origin ) ) + " from player 1, " + int( sqrt( far_d[ i ] ) ) + " from the nearest AI, " + tried + " tried";
			return place;
		}
	}
	misfits = "";	// (one line: maps\_mw2coop::state keeps the last of a frame)
	foreach ( why, count in level.mw2coop_looks_misfit )
		misfits += "; " + count + "x " + why;
	maps\_mw2coop::state( "looks: the places tried did not fit" + misfits );
	wait 0.3;
	// none: where player 1 stands, side by side, the way he looks or the nearest way that fits
	yaw = p1 GetPlayerAngles()[ 1 ];
	turns = [];
	turns[ 0 ] = 0;
	turns[ 1 ] = 45;
	turns[ 2 ] = -45;
	turns[ 3 ] = 90;
	turns[ 4 ] = -90;
	turns[ 5 ] = 135;
	turns[ 6 ] = -135;
	turns[ 7 ] = 180;
	foreach ( turn in turns )
	{
		place = layout( p1.origin, yaw + turn );
		if ( isdefined( place ) )
		{
			place.why = "no quiet place found (" + nodes.size + " nodes, " + far.size + " away from the AI, " + tried + " tried): where player 1 stands";
			return place;
		}
	}
	// nor that: where they stand, facing the way with the most room before them (a ledge by a wall: Cliffhanger, QA 2026-12-15, faced the rock and
	// nobody saw his character); each character as far as that room lets it be, on the ground below if there is one
	place = SpawnStruct();
	place.origin = p1.origin;
	place.yaw = p1 GetPlayerAngles()[ 1 ];
	best = -1;
	pick = place.yaw;
	foreach ( turn in turns )
	{
		yaw = place.yaw + turn;
		fwd = AnglesToForward( ( 0, yaw, 0 ) );
		score = 0;
		foreach ( p in level.players )
		{
			eye = p.origin + ( 0, 0, 56 );
			clear = BulletTrace( eye, eye + fwd * 130, false, p )[ "fraction" ];
			g = BulletTrace( p.origin + fwd * 110 * clear + ( 0, 0, 48 ), p.origin + fwd * 110 * clear - ( 0, 0, 96 ), false, p );
			score += clear * 2;
			if ( g[ "fraction" ] < 1 )
				score += 1;	// (a character standing on something, not over a drop)
		}
		if ( score > best + 0.01 )
		{
			best = score;
			pick = yaw;
		}
	}
	place.yaw = pick;
	place.spots = [];
	place.mannequins = [];
	place.why = "no quiet place found (" + nodes.size + " nodes, " + far.size + " away from the AI, " + tried + " tried): where they stand, turned "
		+ int( AngleClamp180( pick - p1 GetPlayerAngles()[ 1 ] ) ) + " degrees";
	fwd = AnglesToForward( ( 0, place.yaw, 0 ) );
	foreach ( n, p in level.players )
	{
		eye = p.origin + ( 0, 0, 56 );
		clear = BulletTrace( eye, eye + fwd * 130, false, p )[ "fraction" ];
		d = 110;
		if ( clear * 130 < 130 )
			d = max( 40, clear * 130 - 24 );
		m = p.origin + fwd * d;
		g = BulletTrace( m + ( 0, 0, 48 ), m - ( 0, 0, 96 ), false, p );
		if ( g[ "fraction" ] < 1 )
			m = g[ "position" ];
		place.mannequins[ n ] = m;
	}
	return place;
}

// the room at o, the players looking toward yaw: undefined where it does not fit
layout( o, yaw )
{
	fwd = AnglesToForward( ( 0, yaw, 0 ) );
	right = AnglesToRight( ( 0, yaw, 0 ) );
	place = SpawnStruct();
	place.origin = o;
	place.yaw = yaw;
	place.spots = [];
	place.mannequins = [];
	count = level.players.size;
	for ( n = 0; n < count; n++ )
	{
		spot = ground( o + right * ( ( n * 2 - ( count - 1 ) ) * 40 ), o[ 2 ] );
		if ( !isdefined( spot ) )
			return misfit( "no flat ground for player " + ( n + 1 ) );
		m = ground( spot + fwd * 110, spot[ 2 ] );
		if ( !isdefined( m ) )
			return misfit( "no flat ground for a character" );
		if ( !BulletTracePassed( spot + ( 0, 0, 8 ), spot + ( 0, 0, 76 ), false, undefined ) )	// (room to stand)
			return misfit( "no room to stand" );
		if ( !BulletTracePassed( spot + ( 0, 0, 60 ), m + ( 0, 0, 56 ), false, undefined ) || !BulletTracePassed( spot + ( 0, 0, 30 ), m + ( 0, 0, 20 ), false, undefined ) )
			return misfit( "something between a player and his character" );
		if ( !BulletTracePassed( m + ( 0, 0, 8 ), m + ( 0, 0, 76 ), false, undefined ) )
			return misfit( "no room for a character" );
		place.spots[ n ] = spot;
		place.mannequins[ n ] = m;
	}
	return place;
}

text( v )
{
	if ( !isdefined( v ) )
		return "-";
	return "" + v;
}

// (counts why a place did not fit; undefined)
misfit( why )
{
	if ( !isdefined( level.mw2coop_looks_misfit ) )
		level.mw2coop_looks_misfit = [];
	if ( !isdefined( level.mw2coop_looks_misfit[ why ] ) )
		level.mw2coop_looks_misfit[ why ] = 0;
	level.mw2coop_looks_misfit[ why ]++;
	return undefined;
}

// flat ground under p, within 24 units of the height z
ground( p, z )
{
	t = BulletTrace( p + ( 0, 0, 40 ), p - ( 0, 0, 64 ), false, undefined );
	if ( t[ "fraction" ] >= 1 || t[ "normal" ][ 2 ] < 0.85 || abs( t[ "position" ][ 2 ] - z ) > 24 )
		return undefined;
	return t[ "position" ];
}

// a weapon on the ground within 160 units of a spot (counted as a misfit)
near_item( spots, items )
{
	foreach ( spot in spots )
		foreach ( o in items )
			if ( DistanceSquared( spot, o ) < 160 * 160 )
			{
				misfit( "a weapon on the ground" );
				return true;
			}
	return false;
}

// The level's triggers out of the way while the room is open: 10000 units down, as common_scripts\utility::trigger_off moves one (a trigger the level
// turned off already is left as it is). A player in the room touches none: no flag of the story is set, no "press Use" trigger answers the ready key,
// nothing spawns or saves. They come back when the players are back where they stood. Returns how many were moved.
triggers_off()
{
	level.mw2coop_looks_triggers = [];
	foreach ( e in GetEntArray() )
		if ( isdefined( e.classname ) && GetSubStr( e.classname, 0, 7 ) == "trigger" && !( isdefined( e.realOrigin ) && e.origin != e.realOrigin ) )
		{
			e.mw2coop_looks_origin = e.origin;
			e.origin = e.origin + ( 0, 0, -10000 );
			level.mw2coop_looks_triggers[ level.mw2coop_looks_triggers.size ] = e;
		}
	return level.mw2coop_looks_triggers.size;
}

triggers_on()
{
	back = 0;
	foreach ( e in level.mw2coop_looks_triggers )
		if ( isdefined( e ) && isdefined( e.mw2coop_looks_origin ) )
		{
			e.origin = e.mw2coop_looks_origin;
			e.mw2coop_looks_origin = undefined;
			back++;
		}
	level.mw2coop_looks_triggers_back = back;
	level.mw2coop_looks_triggers = undefined;
}

// self: a player. The menu at the left of his view: the title, the head's row, the body's row, the keys.
menu_hud( n )
{
	hud = [];
	texts = [];
	texts[ 0 ] = &"MW2COOP_LOOKS_TITLE";
	if ( n == 0 )
	{
		texts[ 1 ] = &"MW2COOP_LOOKS_ROW_H1";
		texts[ 2 ] = &"MW2COOP_LOOKS_ROW_B1";
	}
	else
	{
		texts[ 1 ] = &"MW2COOP_LOOKS_ROW_H2";
		texts[ 2 ] = &"MW2COOP_LOOKS_ROW_B2";
	}
	texts[ 3 ] = &"MW2COOP_LOOKS_HINT";
	ys = [];
	ys[ 0 ] = -78;
	ys[ 1 ] = -36;
	ys[ 2 ] = -4;
	ys[ 3 ] = 40;
	scales = [];
	scales[ 0 ] = 2.4;
	scales[ 1 ] = 1.9;
	scales[ 2 ] = 1.9;
	scales[ 3 ] = 1.5;
	for ( i = 0; i < 4; i++ )
	{
		h = NewClientHudElem( self );
		h.horzAlign = "left";
		h.vertAlign = "middle";
		h.alignX = "left";
		h.alignY = "middle";
		h.x = 34;
		h.y = ys[ i ];
		h.font = "default";
		h.fontscale = scales[ i ];
		h.alpha = 1;
		h.sort = 1000;
		h.hidewheninmenu = true;
		h.hidewhendead = true;
		h SetText( texts[ i ] );
		hud[ i ] = h;
	}
	back = NewClientHudElem( self );	// a dark backing under the rows, so they read over any picture
	back.horzAlign = "left";
	back.vertAlign = "middle";
	back.alignX = "left";
	back.alignY = "middle";
	back.x = 20;
	back.y = -18;
	back.sort = 999;
	back.alpha = 0.55;
	back.hidewheninmenu = true;
	back.hidewhendead = true;
	back SetShader( "black", 380, 150 );
	hud[ 4 ] = back;
	return hud;
}
