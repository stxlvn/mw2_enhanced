// The looks add-on's fitting room (owner, 2026-12-15: "the fitting room in the level", "at the start of the mission"; as in Cheato's video of the console
// co-op: each player stands before his own character, a menu at the left, and the character changes as the list moves).
//
// Only with the add-on (mw2coop\looks\catalog.txt): the DLL (src/looks.c) then sets
//   mw2coop_looks_n      "<heads> <bodies> <hands>": the lengths of the lists, each list's 0 the mission's own;
//   mw2coop_looks_saved  "<head 1> <body 1> <head 2> <body 2> <hands 1> <hands 2>": the split screen's last choice (indexes);
//   mw2coop_looks_net    "<head 1>_<body 1>_<head 2>_<body 2>_<hands 1>_<hands 2>": a network game's, the host's last one, which the client gets with the session's start
//                        (src/progress.c), and the room's choice at each mission after it (the same frames on both PCs give both the same).
//   mw2coop_looks_w      "<weapon> <weapon> ...": the level's own player weapons (src/looks.c weapons_publish, before this script starts), the room's weapon
//                        rows (owner, 2026-12-15: "the weapons", as the video's Primary Weapon / Secondary Weapon), precached here; the chosen ones are given
//                        as the room closes (weapons_give), the mission's own by default; none in a "once a session" game (owner, 2026-12-16);
//   mw2coop_looks_mode   the lobby's Change of looks row (src/access.c; owner, 2026-12-15), the host's, sent like friendly fire: "0" off (the mission's own
//                        models, no room), "1" once a session (the room at the session's first mission; this script makes it "3" once it has been open, on
//                        both PCs in the same frame, and the next missions keep the choice), "2" before each mission (also when empty: no lobby).
// Without it they are empty and nothing here runs.
// Each player's choice is in mw2coop_looks_p1 / p2, "<head> <body> <row> <state> <primary> <secondary> <hands>" (state 0 playing, 1 choosing, 2 ready;
// the row 0 head, 1 body, 2 hands, 3 and 4 the weapons; a weapon 1 + its index in mw2coop_looks_w, 0 the mission's own; the first-person hands 1 + their
// index in the catalog's hands, 0 the mission's own): this script publishes where it starts, and while the room is open the DLL moves it with the
// players' own buttons (src/looks.c, room_tick: in the game frame, from the commands the server got, set at once there so that both PCs of a network game
// read the same in the frames after). The DLL dresses the players' own copies of their co-op models in it (mw2coop_look_b0 ...: src/transplant.c) and
// draws each player's menu over his view (src/looks_menu.c: the script time stands while the room is open, so no hud element here could follow it).
//
// The mission waits for the room (owner, 2026-12-15: "in that mod the scripts do not start until the fitting room is over"): the title (maps\_introscreen
// patch: intro_wait) starts once it has closed, and while it is open the DLL holds the level: the script time stands (no waiting thread of the level
// goes on) and no entity but the players thinks or animates (the AI, vehicles, movers). The players stand at a quiet place away from the AI meanwhile
// ("move the bodies to another place for the fitting") and go back to where they were.
#include common_scripts\utility;
#include maps\_utility;

#using_animtree( "multiplayer" );

// The split screen and network games alike (owner, 2026-12-15: "it must work in a network game too"). A network game runs it only when both PCs have
// the add-on: it is part of the join fingerprint (src/modver.c "-looks"), so a partner without it (or an iw4x-sp client: src/looks.c is not for it) is told
// so and does not join. Everything here is lockstep-safe: what it reads is the same on both PCs in the same frame.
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
	if ( !isdefined( level.mw2coop_looks_weapons ) )
	{
		// the room's weapons: registered now, while the level starts (a weapon is given later only if it was); the list is the zones' own, so each is there.
		// None in a "once a session" game (owner, 2026-12-16): the room is only at its first mission, and each mission after has its own weapons (the DLL
		// reads the same dvar as the room opens: src/looks.c hold_check)
		if ( GetDvar( "mw2coop_looks_mode" ) == "1" )
			level.mw2coop_looks_weapons = [];
		else
			level.mw2coop_looks_weapons = StrTok( GetDvar( "mw2coop_looks_w" ), " " );
		foreach ( w in level.mw2coop_looks_weapons )
			PrecacheItem( w );
	}
	SetDvar( "mw2coop_looks_hands", "0" );	// (hands_copies, later in the level's first frame)
	body = "mw2coop_look_b" + n;
	head = "mw2coop_look_h" + n;
	SetDvar( body, models[ 0 ] );
	SetDvar( head, models[ 1 ] );
	copies = [];
	copies[ 0 ] = body;
	copies[ 1 ] = head;
	return copies;
}

// maps\_load patch, after maps\_loadout::init_loadout (the level's first frame: the precache is open): each player's own copy of the first-person hands
// the loadout gave player 1, which the fitting room dresses (owner, 2026-12-16: "the hands seen in first person"); the DLL makes the copies at their
// precache (src/transplant.c, the dvar of a copy's name holds the model it copies) and the room's hands row is there only with them (mw2coop_looks_hands).
// Each player wears his own from now on (hands_for: maps\_mw2coop::sync_viewmodel, the boat's passenger).
hands_copies()
{
	if ( !active() || !flag_exist( "mw2coop_looks_done" ) )
		return;
	hands = level.player GetViewModel();
	if ( !isdefined( hands ) || hands == "" || IsSubStr( hands, "mw2coop_look_" ) )
	{
		maps\_mw2coop::state( "looks: no copies of the first-person hands: the loadout gave none" );
		return;
	}
	for ( n = 0; n < 2; n++ )
	{
		SetDvar( "mw2coop_look_v" + n, hands );
		PrecacheModel( "mw2coop_look_v" + n );
	}
	SetDvar( "mw2coop_looks_hands", "1" );
	foreach ( n, p in level.players )
		p SetViewModel( "mw2coop_look_v" + n );
}

// the first-person hands player n wears where the level gives the hands "hands" (a player's GetViewModel): his own copy for the hands it copies (the
// loadout's), the level's for others (a scene's own hands); a copy given (another player's) stands for the hands it copies
hands_for( n, hands )
{
	if ( IsSubStr( hands, "mw2coop_look_v" ) )
		hands = GetDvar( hands );
	if ( hands != "" && GetDvar( "mw2coop_looks_hands" ) == "1" && hands == GetDvar( "mw2coop_look_v" + n ) )
		return "mw2coop_look_v" + n;
	return hands;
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
	level.mw2coop_looks_count[ 2 ] = 1;	// first-person hands (the list's 0 the mission's own)
	if ( counts.size > 2 )
		level.mw2coop_looks_count[ 2 ] = int( counts[ 2 ] );
	// one PC, both players: its last choice (IsSplitScreen() is true in the native split screen: src/native.c; the dvar mw2coop_native_split is not one
	// co-op scripts may read). A network game: the host's last one, which the client got with the session's start, and the room's at each mission after
	// (each PC's own file would part the two games)
	if ( IsSplitScreen() )
		saved = StrTok( GetDvar( "mw2coop_looks_saved" ), " _" );
	else
		saved = StrTok( GetDvar( "mw2coop_looks_net" ), " _" );
	mode = GetDvar( "mw2coop_looks_mode" );
	if ( mode == "0" )
		saved = [];	// (off: the mission's own models)
	// the vision the level sets from here on (maps\_utility::set_vision_set writes it, on both PCs in the same frame; the room shows the level's own
	// while it is open): none yet. Left from another level it could differ between the PCs of a network game
	SetDvar( "vision_set_current", "" );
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
		p.mw2coop_look_hands = 0;
		if ( saved.size > 4 + n )
			p.mw2coop_look_hands = int( saved[ 4 + n ] );
		if ( p.mw2coop_look_hands < 0 || p.mw2coop_look_hands >= level.mw2coop_looks_count[ 2 ] )
			p.mw2coop_look_hands = 0;
		p.mw2coop_look_row = 0;
		p.mw2coop_look_state = 0;
		p publish( n );
	}
	if ( mode == "0" || mode == "3" )
	{
		if ( mode == "0" )
			level.mw2coop_looks_why = "the lobby's change of looks is off: the players wear the mission's own models";
		else
			level.mw2coop_looks_why = "the lobby's change of looks is once a session, and its room has been: the players wear their choice";
		maps\_mw2coop::state( "looks: the fitting room is left out: " + level.mw2coop_looks_why );
		flag_set( "mw2coop_looks_done" );
		return;
	}
	// S.S.D.D. (owner, 2026-12-16: "На тренировке и не нужна примерочная"): no room. The players wear the choice kept from before (the split screen's;
	// a network game's first mission: the mission's own), and a "once a session" game keeps its room for the next mission (the mode stays "1")
	if ( level.script == "trainer" )
	{
		level.mw2coop_looks_why = "S.S.D.D. has no fitting room (once a session: it opens at the next mission)";
		maps\_mw2coop::state( "looks: the fitting room is left out: " + level.mw2coop_looks_why );
		flag_set( "mw2coop_looks_done" );
		return;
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
	if ( isdefined( level.underwater ) && level.underwater )	// (Oil Rig: the swim to the submarine under the level's own black screen, which stood over the room: QA 2026-12-15)
		why = "the mission starts with a scene under water";
	// a mission that starts in a vehicle or a scene (Team Player, Takedown, The Gulag, Second Sun: QA 2026-12-15): they wear the last choice from the
	// start, and the room opens later, at the level's first checkpoint with both on foot (late_room: the game takes a checkpoint only at a safe moment)
	if ( why == "" )
		foreach ( p in level.players )
			if ( p IsLinked() )
			{
				why = "a player is linked at the start (a vehicle or a scene): the room opens at the level's first checkpoint with both on foot";
				level.mw2coop_looks_late = true;
			}
	if ( why != "" )
	{
		level.mw2coop_looks_why = why;	// (QA: maps\_mw2coop::state keeps only the last line of 250 ms, and Ending's knife fight wrote over this one)
		maps\_mw2coop::state( "looks: the fitting room is left out at the start: " + why );
		flag_set( "mw2coop_looks_done" );
		return;
	}
	open_room();
	flag_set( "mw2coop_looks_done" );
}

// maps\_autosave patch (tryAutoSave, once its checks have passed, before the checkpoint is taken): a room left for later (a linked start) opens here when
// both players are on foot, and the checkpoint is taken after it (a load of it does not open the room again). The checks are the game's own for a safe
// moment: no threat near, nobody in a shell shock or flashed, health. In both PCs' level scripts in the same frame (lockstep).
late_room()
{
	if ( !isdefined( level.mw2coop_looks_late ) || !level.mw2coop_looks_late || !active() || level.players.size < 2 )
		return;
	foreach ( p in level.players )
		if ( !IsAlive( p ) || p IsLinked() )
			return;
	level.mw2coop_looks_late = false;
	level.mw2coop_looks_why = undefined;
	maps\_mw2coop::state( "looks: the room left for later opens at the level's first checkpoint with both on foot" );
	open_room();
}

// The room: the players to a quiet place, each before his character, the level held until both are ready, then back where they stood.
open_room()
{
	level.mw2coop_no_follow_was = level.mw2coop_no_follow;
	level.mw2coop_no_follow = true;	// (maps\_mw2coop::follow_leader_teleports: both players move, and back)
	place = quiet_place();
	moved = triggers_off();	// (after the search, which takes a few frames: the triggers where the players stand go only when they do)
	level.mw2coop_looks_moved = moved;
	// a vision the level's intro set (No Russian's elevator: airport_green, QA 2026-12-15) tints the room: the level's own while it is open (the dvar that
	// maps\_utility::set_vision_set keeps is made readable by control.c; room() empties it at the level's start, so it is the same on both PCs of a
	// network game: none yet, or the one the level set since)
	vision_was = GetDvar( "vision_set_current" );
	if ( vision_was != "" && vision_was != level.script )
		VisionSetNaked( level.script, 0 );
	foreach ( n, p in level.players )
		p enter( n, place );
	SetDvar( "mw2coop_split_view", "1" );	// (a slam zoom level shows one picture until its intro, which comes after the room)
	wait 0.25;	// the clients have the room's characters and its menu
	foreach ( n, p in level.players )
		p camera_tell( n );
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
	if ( GetDvar( "mw2coop_looks_mode" ) == "1" )
		SetDvar( "mw2coop_looks_mode", "3" );	// (once a session: this was its room; the lobby sets the row's own value again for the next session)
	maps\_mw2coop::state( "looks: the fitting room closed: player 1 " + GetDvar( "mw2coop_looks_p1" ) + ", player 2 " + GetDvar( "mw2coop_looks_p2" ) );
	if ( !isdefined( level.mw2coop_looks_closed ) )
		level.mw2coop_looks_closed = 0;
	level.mw2coop_looks_closed++;	// (QA)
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
	SetDvar( "mw2coop_looks_p" + ( n + 1 ), self.mw2coop_look[ 0 ] + " " + self.mw2coop_look[ 1 ] + " " + self.mw2coop_look_row + " " + self.mw2coop_look_state + " 0 0 "
		+ self.mw2coop_look_hands );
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
	if ( isdefined( place.yaws[ n ] ) )
		yaw = place.yaws[ n ];
	if ( isdefined( place.spots[ n ] ) )
		spot = place.spots[ n ];
	self SetOrigin( spot );
	// the view a little down to his character's chest, as in the video: 5 degrees on flat ground, more where the character stands lower (Invasion's
	// street below the pavement showed player 2 only its head, QA 2026-12-15), less where it stands higher. On the anchor: linked
	// with no room to turn, his view is the anchor's (its pitch 0 left the view level whatever SetPlayerAngles said)
	pitch = AngleClamp180( VectorToAngles( place.mannequins[ n ] + ( 0, 0, 53 ) - ( spot + ( 0, 0, 60 ) ) )[ 0 ] );
	if ( pitch < -10 )
		pitch = -10;
	if ( pitch > 25 )
		pitch = 25;
	self.mw2coop_room_anchor = Spawn( "script_model", spot );
	self.mw2coop_room_anchor SetModel( "tag_origin" );
	self.mw2coop_room_anchor.angles = ( pitch, yaw, 0 );
	self SetPlayerAngles( ( pitch, yaw, 0 ) );
	// a player the level laid down with standing and crouching both taken away (Just Like Old Times' start, af_caves intro_player) cannot be linked:
	// engine error "All stances (standing & crouching) disallowed for linked player" and the level ended at its start (QA 2026-12-15). He may crouch
	// while the room is open; leaving, he lies down again as the level wants (the level gives the stances back itself when its intro is over)
	self.mw2coop_room_prone = self GetStance() == "prone";
	if ( self.mw2coop_room_prone )
		self AllowCrouch( true );
	self PlayerLinkToDelta( self.mw2coop_room_anchor, "tag_origin", 1, 0, 0, 0, 0 );
	// his character, three times in one place: as it holds a rifle, a pistol and a launcher (owner, 2026-12-16: a pistol held as a rifle), one of them
	// seen at a time
	models = [];
	models[ 0 ] = self.mw2coop_body;
	models[ 1 ] = self.mw2coop_head;
	poses = [];
	for ( pose = 0; pose < 3; pose++ )
	{
		poses[ pose ] = Spawn( "script_model", place.mannequins[ n ] );
		poses[ pose ].angles = ( 0, yaw + 180, 0 );
		poses[ pose ] maps\_mw2coop_bodies::mannequin( models, pose );
	}
	// his gun in its hands, as in the video: the mission's, and while the room is open the one chosen in its weapon rows (the DLL changes it in the held
	// frames from the players' commands, shows the character whose hands fit it and hides the parts the weapon has not, as a scope it was not given:
	// "mw2coop_looks_g1" tells it the three characters, the one seen, and the gun)
	gun_model = "";
	gun = self GetCurrentWeapon();
	if ( !isdefined( gun ) || gun == "none" )
	{
		have = self GetWeaponsListPrimaries();
		if ( have.size )
			gun = have[ 0 ];
	}
	seen = 0;
	if ( isdefined( gun ) && gun != "none" )
	{
		class = WeaponClass( gun );
		if ( class == "pistol" )
			seen = 1;
		else if ( class == "rocketlauncher" )
			seen = 2;
		gun_model = GetWeaponModel( gun );
		if ( isdefined( gun_model ) && gun_model != "" )
			poses[ seen ] Attach( gun_model, "tag_weapon_right" );
		else
			gun_model = "";
	}
	if ( gun_model == "" )
		gun = "";
	for ( pose = 0; pose < 3; pose++ )
		if ( pose != seen )
			poses[ pose ] Hide();
	SetDvar( "mw2coop_looks_g" + ( n + 1 ), poses[ 0 ] GetEntityNumber() + " " + poses[ 1 ] GetEntityNumber() + " " + poses[ 2 ] GetEntityNumber() + " " + seen + " " + gun_model + " " + gun );
	self.mw2coop_room_mannequins = poses;
	self.mw2coop_room_seen = seen;
	// his own first-person hands, which the room's hands row shows him (a level that gave player 2 none yet: maps\_mw2coop::sync_viewmodel)
	if ( GetDvar( "mw2coop_looks_hands" ) == "1" )
		self SetViewModel( "mw2coop_look_v" + n );
	self.mw2coop_look_state = 1;
	self publish( n );
}

// self: a player in the room, his character before him. The DLL's camera (src/looks.c cam_read: the head row brings his view close to his character's
// face) is told the anchor his view rides on, where it stands and looks, his eyes over it, and his character's eyes: "mw2coop_looks_c1" / _c2
camera_tell( n )
{
	a = self.mw2coop_room_anchor;
	m = self.mw2coop_room_mannequins[ self.mw2coop_room_seen ];
	eyes = m GetTagOrigin( "tag_eye" );
	eye = self GetEye();
	SetDvar( "mw2coop_looks_c" + ( n + 1 ), a GetEntityNumber() + " " + a.origin[ 0 ] + " " + a.origin[ 1 ] + " " + a.origin[ 2 ] + " " + a.angles[ 0 ] + " " + a.angles[ 1 ] + " "
		+ ( eye[ 2 ] - a.origin[ 2 ] ) + " " + eyes[ 0 ] + " " + eyes[ 1 ] + " " + eyes[ 2 ] );
}

// self: a player. Out of the room, back where he stood, as he was.
leave( n )
{
	foreach ( m in self.mw2coop_room_mannequins )
		m Delete();
	SetDvar( "mw2coop_looks_g" + ( n + 1 ), "" );
	SetDvar( "mw2coop_looks_c" + ( n + 1 ), "" );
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
	self weapons_give( n );
}

// self: a player out of the room. The weapons he chose: the primary in the place of his first primary weapon, the secondary in the place of his second
// (or beside it); a weapon he has already is only taken in hand, and a chosen one is never taken for the other. Both PCs read the same choice here (the
// DLL set it in the game frame).
weapons_give( n )
{
	v = StrTok( GetDvar( "mw2coop_looks_p" + ( n + 1 ) ), " " );
	if ( v.size < 6 || !isdefined( level.mw2coop_looks_weapons ) )
		return;
	chosen = [];
	for ( slot = 0; slot < 2; slot++ )
	{
		chosen[ slot ] = "";
		i = int( v[ 4 + slot ] );
		if ( i > 0 && i <= level.mw2coop_looks_weapons.size )
			chosen[ slot ] = level.mw2coop_looks_weapons[ i - 1 ];
	}
	have = self GetWeaponsListPrimaries();
	given = "";
	if ( have.size == 0 && ( chosen[ 0 ] != "" || chosen[ 1 ] != "" ) )
	{
		// a mission that starts with no weapons gives them itself later (S.S.D.D.: the range's table): nothing given ahead of it
		maps\_mw2coop::state( "looks: player " + ( n + 1 ) + " has no weapons at this mission's start: the chosen ones are not given" );
		self.mw2coop_looks_given = "none: no weapons at the start";	// (QA)
		return;
	}
	// each player's own choice: maps\_mw2coop::sync_weapons would hand player 1's new weapons to player 2 as a level's gift (QA 2026-12-15, Invasion:
	// player 2 ended with three, two of them player 1's) and take from him what player 1 gave up; it lets a change pass while this hold lasts, as for a
	// checkpoint's weapons put back
	if ( chosen[ 0 ] != "" || chosen[ 1 ] != "" )
		level.mw2coop_sync_hold = GetTime() + 1500;
	for ( slot = 0; slot < 2; slot++ )
	{
		w = chosen[ slot ];
		if ( w == "" )
			continue;
		if ( !self HasWeapon( w ) )
		{
			if ( isdefined( have[ slot ] ) && have[ slot ] != chosen[ 0 ] && have[ slot ] != chosen[ 1 ] && self HasWeapon( have[ slot ] ) )
				self TakeWeapon( have[ slot ] );
			self GiveWeapon( w );
			self GiveMaxAmmo( w );
		}
		if ( slot == 0 || chosen[ 0 ] == "" )
			self SwitchToWeapon( w );
		given += " " + w;
	}
	if ( given != "" )
		maps\_mw2coop::state( "looks: player " + ( n + 1 ) + " takes" + given );
	self.mw2coop_looks_given = given;	// (QA)
}

// Where the room stands: the nearest path node (within 2500 units of player 1, no higher or lower than 400) at least 700 units from every AI, outside
// every trigger, with flat ground for the players back to back and for their characters before them (layout) and nothing between; with none that far
// from the AI the one farthest from them (at least 300). Else the players stay where they are, each turned away from the other.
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
		foreach ( n, p in level.players )
		{
			dir = away( n, fwd );
			eye = p.origin + ( 0, 0, 56 );
			clear = BulletTrace( eye, eye + dir * 100, false, p )[ "fraction" ];
			g = BulletTrace( p.origin + dir * 75 * clear + ( 0, 0, 48 ), p.origin + dir * 75 * clear - ( 0, 0, 96 ), false, p );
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
	place.yaws = [];
	place.mannequins = [];
	place.why = "no quiet place found (" + nodes.size + " nodes, " + far.size + " away from the AI, " + tried + " tried): where they stand, turned "
		+ int( AngleClamp180( pick - p1 GetPlayerAngles()[ 1 ] ) ) + " degrees";
	fwd = AnglesToForward( ( 0, place.yaw, 0 ) );
	foreach ( n, p in level.players )
	{
		dir = away( n, fwd );
		place.yaws[ n ] = VectorToAngles( dir )[ 1 ];
		eye = p.origin + ( 0, 0, 56 );
		clear = BulletTrace( eye, eye + dir * 100, false, p )[ "fraction" ];
		d = 75;
		if ( clear * 100 < 100 )
			d = max( 40, clear * 100 - 24 );
		m = p.origin + dir * d + AnglesToRight( ( 0, place.yaws[ n ], 0 ) ) * 8;
		g = BulletTrace( m + ( 0, 0, 48 ), m - ( 0, 0, 96 ), false, p );
		if ( g[ "fraction" ] < 1 )
			m = g[ "position" ];
		place.mannequins[ n ] = m;
	}
	return place;
}

// the way player n looks where the players stay where they stand: along fwd or back, away from the other player (his character is then behind the
// other, who does not see it)
away( n, fwd )
{
	if ( level.players.size < 2 || n > 1 )
		return fwd;
	along = VectorDot( level.players[ n ].origin - level.players[ 1 - n ].origin, fwd );
	if ( along > 4 || ( along >= -4 && n == 0 ) )
		return fwd;
	return fwd * -1;
}

// the room at o, player 1 looking toward yaw: undefined where it does not fit.
// As in Cheato's video (owner, 2026-12-15: "the camera as in the video"; "in his own window a player must not see the other's looks before the mission"):
// the players stand back to back, player 1 looking toward yaw and player 2 the other way, each with his character close before him (75 units: from the
// knees up in his view, the head near the top) and a little right of the middle (the menu is at the left). The other's character and the other player
// himself are behind him, in split screen and in a network game alike.
layout( o, yaw )
{
	place = SpawnStruct();
	place.origin = o;
	place.yaw = yaw;
	place.spots = [];
	place.yaws = [];
	place.mannequins = [];
	count = level.players.size;
	for ( n = 0; n < count; n++ )
	{
		place.yaws[ n ] = yaw + 180 * ( n % 2 );
		fwd = AnglesToForward( ( 0, place.yaws[ n ], 0 ) );
		right = AnglesToRight( ( 0, place.yaws[ n ], 0 ) );
		spot = ground( o + fwd * 18, o[ 2 ] );
		if ( !isdefined( spot ) )
			return misfit( "no flat ground for player " + ( n + 1 ) );
		m = ground( spot + fwd * 75 + right * 8, spot[ 2 ] );
		if ( !isdefined( m ) )
			return misfit( "no flat ground for a character" );
		if ( !BulletTracePassed( spot + ( 0, 0, 8 ), spot + ( 0, 0, 76 ), false, undefined ) )	// (room to stand)
			return misfit( "no room to stand" );
		if ( !BulletTracePassed( spot + ( 0, 0, 60 ), m + ( 0, 0, 56 ), false, undefined ) || !BulletTracePassed( spot + ( 0, 0, 30 ), m + ( 0, 0, 20 ), false, undefined ) )
			return misfit( "something between a player and his character" );
		// bushes, hedges and tall grass, which a bullet passes and the AI's sight does not (Wolverines' hedge and The Hornet's Nest's grass stood before
		// the characters, QA 2026-12-15): the view from his eyes to his character's head, knees and both sides
		eye = spot + ( 0, 0, 60 );
		if ( !SightTracePassed( eye, m + ( 0, 0, 60 ), false, undefined ) || !SightTracePassed( eye, m + ( 0, 0, 20 ), false, undefined )
			|| !SightTracePassed( eye, m + right * 26 + ( 0, 0, 40 ), false, undefined ) || !SightTracePassed( eye, m - right * 26 + ( 0, 0, 40 ), false, undefined ) )
			return misfit( "foliage between a player and his character" );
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

