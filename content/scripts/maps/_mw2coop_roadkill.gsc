// mw2coop: Team Player (roadkill) for two players. Called from mw2coop/patches/maps/
// roadkill_code.gsc.patch and roadkill.gsc.patch; outside a co-op campaign session every entry
// point does what the original code did.
//
// The player's Humvee: whoever reaches the glowing seat first is the gunner (the game's get-in
// animation and the 50 cal turret); the other boards the same door onto a rear seat; the convoy
// (flag "player_gets_in") leaves once both are in. Swapping places (hold Use) is switched off, see
// swap_enabled(). At the end of the ride both get out where they are.
#include common_scripts\utility;
#include maps\_utility;

// Owner, 2026-11-04: no swapping of the gunner and the passenger in Team Player (the feature stays in the
// file, off). Without it no hint is shown and Use does nothing in the Humvee.
swap_enabled()
{
	return false;
}

swap_hold_time()
{
	return 1.0;	// seconds the passenger holds Use to swap
}

board_wait_time()
{
	return 30;	// seconds the convoy waits for the second player before seating him
}

// Seat view arcs for the passenger (right, left, up, down); weapons stay usable.
seat_arcs()
{
	arcs = [];
	arcs[ 0 ] = 120;
	arcs[ 1 ] = 120;
	arcs[ 2 ] = 45;
	arcs[ 3 ] = 30;
	return arcs;
}

// player_ride_vehicle(): the seat was triggered by user (a player) or by player 1 coming close.
boarding_gunner( user )
{
	level.mw2coop_gunner = level.player;
	if ( maps\_mw2coop::is_campaign_coop() && isdefined( user ) && IsPlayer( user ) )
		level.mw2coop_gunner = user;
	maps\_mw2coop::state( "roadkill: gunner is " + player_text( level.mw2coop_gunner ) );
	return level.mw2coop_gunner;
}

// player_ride_vehicle(), where it set "player_gets_in". self: the player's Humvee.
gunner_boarded()
{
	if ( !maps\_mw2coop::is_campaign_coop() )
	{
		flag_set( "player_gets_in" );
		return;
	}
	self thread partner_boards_then_go();
}

partner_boards_then_go()
{
	// the gunner's get-in animation ends on the turret
	while ( !isdefined( level.player_turret ) || !isdefined( level.player_turret GetTurretOwner() ) )
		wait 0.05;
	partner = maps\_mw2coop::other_player( maps\_mw2coop::vehicle_gunner() );
	if ( isdefined( partner ) && IsAlive( partner ) )
		self partner_boards( partner );
	flag_set( "player_gets_in" );
	self thread swap_seats();
}

// self: the player's Humvee. The same glowing seat again, for the second player.
partner_boards( partner )
{
	self HidePart( "tag_seat_rb_hide" );
	chair = Spawn( "script_model", ( 0, 0, 0 ) );
	chair SetModel( "vehicle_hummer_seat_rb_obj" );
	chair LinkTo( self, "tag_seat_rb_attach", ( 0, 0, 0 ), ( 0, 0, 0 ) );
	maps\_mw2coop::state( "roadkill: waiting for " + player_text( partner ) + " to board" );
	waited = 0;
	while ( waited < board_wait_time() )
	{
		if ( Distance( chair.origin, partner.origin ) < 80 && !maps\_mw2coop::is_downed( partner ) )
			break;
		wait 0.05;
		waited += 0.05;
	}
	chair Delete();
	self ShowPart( "tag_seat_rb_hide" );
	self seat_partner( partner );
	if ( waited >= board_wait_time() )
		maps\_mw2coop::state( "roadkill: " + player_text( partner ) + " seated after " + board_wait_time() + " s" );
}

// self: the player's Humvee.
seat_partner( partner )
{
	arcs = seat_arcs();
	level.mw2coop_roadkill_seat = self maps\_mw2coop::seat_partner_in_vehicle( partner, arcs[ 0 ], arcs[ 1 ], arcs[ 2 ], arcs[ 3 ], "", true );
	self thread ride_peace();
	// he boards looking at the gunner, whose legs fill the screen (owner's playtest, 2026-10-23):
	// start him looking ahead
	wait 0.05;
	if ( isdefined( partner ) && IsAlive( partner ) )
		partner SetPlayerAngles( ( 0, self.angles[ 1 ], 0 ) );
}

// The passenger's bullets pass through the gunner's legs in the cab roof (owner's playtest,
// 2026-10-23: the second player hurt the first all the time); on the ride nobody hurts the other.
// self: the player's Humvee.
ride_peace()
{
	if ( isdefined( level.mw2coop_ride_peace ) )
		return;
	level.mw2coop_ride_peace = true;
	old = GetDvar( "g_friendlyfireDamageScale" );
	SetSavedDvar( "g_friendlyfireDamageScale", 0 );
	// with the lobby's friendly fire off every player already gets the partner's damage back (maps\_mw2coop::give_back_partner_damage): a second
	// give-back healed the gunner by one for each of the passenger's bullets (audit 2026-11-18, GSC F6)
	if ( GetDvar( "mw2coop_ff" ) != "0" )
		foreach ( player in level.players )
			player thread ride_give_back();
	level waittill( "mw2coop_ride_ends" );
	SetSavedDvar( "g_friendlyfireDamageScale", old );
	level.mw2coop_ride_peace = undefined;
}

// self: a player. The 1 damage a hit that is left at scale 0 comes back.
ride_give_back()
{
	self endon( "death" );
	level endon( "mw2coop_ride_ends" );
	for ( ;; )
	{
		self waittill( "damage", amount, attacker );
		if ( !isdefined( attacker ) || !IsPlayer( attacker ) || attacker == self )
			continue;
		self.health = int( min( self.maxhealth, self.health + amount ) );
	}
}

// Start points that begin on the turret (player_turret_humvee). self: the player's Humvee.
partner_rides_now()
{
	if ( !maps\_mw2coop::is_campaign_coop() )
		return;
	if ( !isdefined( level.mw2coop_gunner ) )
		level.mw2coop_gunner = level.player;
	wait 0.05;
	partner = maps\_mw2coop::other_player( level.mw2coop_gunner );
	if ( isdefined( partner ) && IsAlive( partner ) )
		self seat_partner( partner );

	// Observed in co-op: the start point links player 1 in its first frame, before the Humvee is
	// moved to the start of its path; he stays behind (using the turret from afar) and the link
	// drops about 2 s later. Mount him again once the Humvee is in place.
	wait 1;
	gunner = maps\_mw2coop::vehicle_gunner();
	if ( isdefined( level.player_turret ) && Distance( gunner.origin, level.player_turret.origin ) > 150 )
	{
		gunner EnableTurretDismount();
		level.player_turret UseBy( gunner );
		wait 0.05;
		if ( gunner IsLinked() )
			gunner Unlink();
		wait 0.05;
		self mount_turret( gunner );
		maps\_mw2coop::state( "roadkill: " + player_text( gunner ) + " mounted the turret again after the start point" );
	}
	self thread swap_seats();
}

// self: the player's Humvee.
swap_seats()
{
	if ( !swap_enabled() )
		return;
	level endon( "mw2coop_ride_ends" );
	level endon( "ride_ends" );
	hinted = undefined;
	for ( ;; )
	{
		wait 0.05;
		seat = level.mw2coop_roadkill_seat;
		if ( !isdefined( seat ) || !isdefined( level.player_turret ) )
			return;
		passenger = seat.mw2coop_player;
		// whoever becomes the passenger (boarding, or after a swap) is told how to swap
		if ( isdefined( passenger ) && ( !isdefined( hinted ) || hinted != passenger ) )
		{
			hinted = passenger;
			passenger thread swap_hint();
		}
		// either of them may ask: the passenger for the turret, the gunner to give it up (owner's
		// playtest, 2026-10-23: only one of the two could swap)
		gunner = maps\_mw2coop::vehicle_gunner();
		asker = undefined;
		if ( isdefined( passenger ) && passenger UseButtonPressed() )
			asker = passenger;
		else if ( isdefined( passenger ) && isdefined( gunner ) && gunner != passenger && gunner UseButtonPressed() )
			asker = gunner;
		if ( !isdefined( asker ) )
			continue;
		held = 0;
		while ( asker UseButtonPressed() && held < swap_hold_time() )
		{
			wait 0.05;
			held += 0.05;
		}
		if ( held < swap_hold_time() )
			continue;
		self swap( seat );
		while ( asker UseButtonPressed() )
			wait 0.05;	// let go first
	}
}

// self: the passenger. "Hold [Use] to take the turret" on his screen for a few seconds (a
// localized string from mw2coop.str; the game puts in his Use key).
swap_hint()
{
	self notify( "mw2coop_swap_hint" );
	self endon( "mw2coop_swap_hint" );
	if ( isdefined( self.mw2coop_swap_hint_elem ) )
		self.mw2coop_swap_hint_elem Destroy();
	elem = maps\_hud_util::createClientFontString( "default", 1.5 );
	elem maps\_hud_util::setPoint( "CENTER", undefined, 0, 100 );
	elem.foreground = true;
	elem.hidewheninmenu = true;
	elem SetText( &"MW2COOP_SWAP_SEATS" );
	self.mw2coop_swap_hint_elem = elem;
	level waittill_any_timeout( 6, "mw2coop_ride_ends", "ride_ends" );
	elem FadeOverTime( 0.5 );
	elem.alpha = 0;
	wait 0.5;
	elem Destroy();
	self.mw2coop_swap_hint_elem = undefined;
}

// self: the player's Humvee.
swap( seat )
{
	turret = level.player_turret;
	prev_gunner = maps\_mw2coop::vehicle_gunner();
	next_gunner = seat.mw2coop_player;

	// a second UseBy takes the gunner off the turret (it also unlinks him). Each step gets its
	// own server frame: linking the old gunner to the seat in the frame he leaves the turret
	// crashed both machines on the second swap (TeleportPlayer on an entity without a client,
	// rva 0x15f515).
	prev_gunner EnableTurretDismount();
	turret UseBy( prev_gunner );
	wait 0.05;
	if ( prev_gunner IsLinked() )
		prev_gunner Unlink();
	next_gunner Unlink();
	wait 0.05;

	// the passenger takes the turret
	self mount_turret( next_gunner );
	wait 0.05;

	// the old gunner takes the seat
	seat maps\_mw2coop::link_to_seat( prev_gunner );
	wait 0.05;
	prev_gunner SetPlayerAngles( ( 0, self.angles[ 1 ], 0 ) );
	maps\_mw2coop::state( "roadkill: seats swapped, gunner is " + player_text( next_gunner ) );
}

// self: the player's Humvee. Puts player on its turret, as player_gets_on_turret() does.
mount_turret( player )
{
	turret = level.player_turret;
	player EnableWeapons();
	player AllowCrouch( true );
	player AllowProne( true );
	player PlayerLinkToDelta( self, "tag_player", 0.35, 360, 360, 45, 30, true );
	turret MakeUsable();
	turret SetMode( "manual" );
	turret UseBy( player );
	turret MakeUnusable();
	player SetPlayerAngles( ( 0, self.angles[ 1 ], 0 ) );
	player DisableTurretDismount();
	level.mw2coop_gunner = player;
}

// roadkill.gsc, right before the ride ends (player 1 is unlinked and the turret deleted there).
ride_ends()
{
	if ( !maps\_mw2coop::is_campaign_coop() )
		return;
	level notify( "mw2coop_ride_ends" );
	gunner = maps\_mw2coop::vehicle_gunner();
	if ( gunner != level.player && isdefined( level.player_turret ) )
	{
		org = gunner.origin;
		gunner EnableTurretDismount();
		level.player_turret UseBy( gunner );
		gunner Unlink();
		gunner SetOrigin( org );
	}
	seat = level.mw2coop_roadkill_seat;
	level.mw2coop_roadkill_seat = undefined;
	if ( isdefined( seat ) )
		seat maps\_mw2coop::release_seat();
	level.mw2coop_gunner = undefined;
}

player_text( player )
{
	if ( player == level.player )
		return "player 1";
	return "player 2";
}


// Shepherd's "get on the line" scene (shepherd_roams_battlefield): self is player 2, linked to
// player 1's view rig as well (the players have no bodies to collide).
share_scene_rig( rig, arc )
{
	self AllowProne( false );
	self AllowCrouch( false );
	self DisableWeapons();
	self PlayerLinkToDelta( rig, "tag_player", 1, arc, arc, arc, arc, 1 );
}

leave_scene_rig()
{
	self Unlink();
	self teleport_next_to_player1();
	self AllowProne( true );
	self AllowCrouch( true );
	self EnableWeapons();
}

teleport_next_to_player1()
{
	self thread maps\_mw2coop::teleport_to_partner_when_safe( level.player, 5 );
}
