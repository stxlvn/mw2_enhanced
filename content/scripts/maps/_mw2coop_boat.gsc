// mw2coop: the Endgame boat chase (af_chase) for two players. Called from the patches of
// maps/af_chase_code.gsc and maps/af_chase_waterfall.gsc (tools/gen_boat_patches.py). Those
// scripts are byte-identical in the af_chase and ending zones, so this file names only them and
// the common scripts. Outside a co-op campaign session every entry point does what the original
// code did.
//
// Owner's design (2026-10-21): whoever mounts the boat first drives it (the level's player,
// level.mw2coop_lead, every level.player of the chase); the other player rides in the boat as a
// gunner and keeps his own Mini-Uzi. On this mission the two co-op players cannot hurt each other
// or Price, and the front passenger is invulnerable for the ride: he cannot steer the boat and
// cannot be revived if he goes down. The driver remains vulnerable, as in the original chase.
#include common_scripts\utility;
#include maps\_utility;
#using_animtree( "generic_human" );

coop()
{
	return maps\_mw2coop::is_campaign_coop() && isdefined( level.player2 );
}

// price_position_switch() and set_price_auto_switch_pose(): in co-op Price stays on his tube
// (the right one, his "left" pose) and the passenger keeps the other: two gunners, a side each.
price_keeps_tube()
{
	return coop();
}

player_name( player )
{
	if ( player == level.player )
		return "player 1";
	return "player 2";
}

// --------------------------------------------------------------------------------------------
// Mission-specific damage protection

// Called from maps\_mw2coop::main() at the start of af_chase, not from the boat trigger: neither
// player should be able to hurt the other or Price at any point in this mission. The next level's
// normal friendly_fire_setting() restores the lobby's choice.
start_damage_protection()
{
	if ( !coop() || isdefined( level.mw2coop_af_chase_damage_protection ) )
		return;
	level.mw2coop_af_chase_damage_protection = true;
	// Each player keeps his own weapons on this level. In particular, do not mirror the driver's
	// RPD or auto-switch the linked passenger to the driver's current weapon.
	level.mw2coop_weapon_sync = "own";
	SetSavedDvar( "g_friendlyfireDamageScale", 0 );
	// At scale 0 the engine can still apply one point per hit. Use the mission-specific watcher
	// for both lobby settings: it also recognizes damage attributed to a player-owned script weapon.
	foreach ( player in level.players )
		player thread return_partner_damage();
	level thread wait_for_price_damage_guard();
	maps\_mw2coop::state( "af_chase: own weapon inventories; partner damage disabled; player damage to Price returned" );
}

// Price can be assigned by the level script after the co-op framework's main() has started.
wait_for_price_damage_guard()
{
	level endon( "mw2coop_level_end" );
	for ( ;; )
	{
		if ( isdefined( level.price ) )
		{
			level.price thread return_player_damage_to_price();
			return;
		}
		wait 0.05;
	}
}

// Resolve a damage source back to one of the two local players. Normal bullets report the
// player directly; mounted/scripted weapons may report their turret or proxy entity instead.
// Follow only explicit ownership links, so enemy AI and enemy boats remain valid damage sources.
player_damage_source( attacker )
{
	for ( depth = 0; depth < 3; depth++ )
	{
		if ( !isdefined( attacker ) )
			return undefined;
		if ( attacker == level.player || attacker == level.player2 )
			return attacker;
		next = undefined;
		if ( isdefined( attacker.code_classname ) && attacker.code_classname == "misc_turret" )
			next = attacker GetTurretOwner();
		if ( !isdefined( next ) && isdefined( attacker.owner ) )
			next = attacker.owner;
		if ( !isdefined( next ) || next == attacker )
			return undefined;
		attacker = next;
	}
	return undefined;
}

// The engine can still apply residual damage at zero friendly-fire scale. Undo only damage
// attributed to the other co-op player (directly or through a player-owned script weapon).
return_partner_damage()
{
	self endon( "death" );
	level endon( "mw2coop_level_end" );
	partner = maps\_mw2coop::other_player( self );
	for ( ;; )
	{
		self waittill( "damage", amount, attacker );
		if ( !isdefined( amount ) || amount <= 0 )
			continue;
		if ( player_damage_source( attacker ) != partner )
			continue;
		if ( isdefined( self.maxhealth ) )
			self.health = int( min( self.maxhealth, self.health + amount ) );
		else
			self.health += amount;
	}
}

// Do not make Price invulnerable to the enemy boats: only undo damage attributed to one of the
// two local co-op players, including damage routed through a player-owned script weapon. The
// damage notify is emitted after health is reduced, so adding that amount back preserves his
// previous health without changing enemy damage behavior.
return_player_damage_to_price()
{
	self endon( "death" );
	level endon( "mw2coop_level_end" );
	for ( ;; )
	{
		self waittill( "damage", amount, attacker );
		source = player_damage_source( attacker );
		if ( !isdefined( source ) )
			continue;
		if ( !isdefined( amount ) || amount <= 0 )
			continue;
		if ( isdefined( self.maxhealth ) )
			self.health = int( min( self.maxhealth, self.health + amount ) );
		else
			self.health += amount;
	}
}

// --------------------------------------------------------------------------------------------
// Boarding

// trigger_boat_mount(), self: the trigger at the jetty: the player who set it off drives.
boat_mount( who )
{
	if ( !coop() || flag( "player_on_boat" ) || !isdefined( who ) || !IsPlayer( who ) )
		return;
	level.mw2coop_lead = who;
}

// setup_boat_for_drive(), once the driver is on the boat (also the start points' UseBy): the
// other player lies at the bow as the second gunner. (The driver's stance cannot be changed: the
// boat already forbids him to crouch, and no stance left drops the session, "All stances
// disallowed for linked player".)
boat_boarded()
{
	if ( !coop() )
		return;
	driver = level.mw2coop_lead;
	passenger = maps\_mw2coop::other_player( driver );
	maps\_mw2coop::state( "boat: " + player_name( driver ) + " drives" );
	// QA drives through this (maps\_mw2coop_qa names no chase script)
	level.mw2coop_qa_boat_autopilot = ::qa_autopilot;
	if ( isdefined( passenger ) && IsAlive( passenger ) )
		passenger thread passenger_ride( level.players_boat );
}

// self: the front passenger. Some mission scripts toggle invulnerability during the chase,
// so keep it enabled while he is the boat passenger. Stop it explicitly at the waterfall.
maintain_boat_passenger_invulnerability()
{
	self endon( "death" );
	self endon( "mw2coop_boat_invulnerability_end" );
	level endon( "mw2coop_level_end" );
	for ( ;; )
	{
		self EnableInvulnerability();
		if ( self.health < self.maxhealth )
			self.health = self.maxhealth;
		wait 0.05;
	}
}

// self: the passenger. He lies at the bow as Price does, with Price's own boat animations
// (maps\_zodiac_ai): Price's "left" pose lies on the right tube and aims ahead and across to the
// left, "right" is the mirror. In co-op Price keeps his "left" pose (price_keeps_tube) and the
// passenger takes the other, so each covers a side; should anything still turn Price over, the
// passenger turns too. A player's body cannot play those animations, so his own model is
// removed and a body plays them (attached at tag_guy2, as Price is); his view is at its eyes,
// it aims where he looks, and he looks as far as the pose aims (owner, 2026-10-21: "the same
// position as Price, both lying, on opposite sides"; his view limited). The body only shows: it
// has no collision, and his shots and the hits on him are his player's, whose eyes are its
// eyes. Both lockstep machines pose it from the same input (his view angles).
passenger_ride( boat )
{
	self endon( "death" );
	level endon( "mw2coop_level_end" );
	boat endon( "death" );
	// The front passenger cannot steer and has no revive path in this sequence. Keep only this
	// player invulnerable for the boat ride; the driver remains subject to normal mission damage.
	self.mw2coop_boat_invulnerable = true;
	self EnableInvulnerability();
	self thread maintain_boat_passenger_invulnerability();
	pose = other_pose( price_pose() );
	body = Spawn( "script_model", boat GetTagOrigin( "tag_guy2" ) );
	body.angles = boat GetTagAngles( "tag_guy2" );
	// Price's boat body (body_desert_tf141_zodiac, the level's TF141 desert uniform) with the
	// player's own head: the boat animations are made for that skeleton. On the player's
	// multiplayer body (coop_body_*) they bent the upper body forward and down, head 30 units
	// low, and the body looked thrown about (QA boat, same pose as Price: Price's model matched
	// him to 2 units, the co-op model did not).
	body SetModel( level.price.model );
	if ( isdefined( self.mw2coop_head ) )
		body Attach( self.mw2coop_head, "", true );
	body UseAnimTree( #animtree );
	// at the tag as Price: the poses themselves lie him on his tube, the mirror of Price's
	body LinkTo( boat, "tag_guy2", ( 0, 0, 0 ), ( 0, 0, 0 ) );
	level.mw2coop_boat_body = body;
	body thread body_holds_weapon( self );
	body body_pose( pose );
	// his own player model goes: linked to the seat it played its in-air animation and hung
	// over the bow (driver's screenshots, 2026-10-21); neither Hide nor hideOnClient hides a
	// co-op player. The game's own way: maps\_loadout::UpdateModel() with no model function.
	// The body is hidden from himself, as the game does for a dog attack's drone
	// (animscripts\dog\dog_combat PlayerView_Show)
	self maps\_utility::SetModelFunc( undefined );
	// SetModelFunc removes the passenger's player model, but the first-person hands must remain
	// available for his current weapon. Do this synchronously: after fast_restart the second
	// cgame context can start drawing before sync_weapons()' periodic viewmodel copy runs.
	sync_passenger_viewmodel( self );
	body hideOnClient( self );
	// without his model his name floated far ahead of the boat on the driver's screen: no names
	// in the boat (the DLL draws them at size 0, as in the knife fight)
	SetDvar( "mw2coop_hide_names", "1" );
	wait 0.4;	// the pose blends in over 0.2 s; his view goes to its eyes once it lies

	seat = spawn_tag_origin();
	seat.origin = seat_rest( boat, pose );
	seat.angles = ( 0, boat.angles[ 1 ] + seat_center( pose ), 0 );
	seat LinkTo( boat );
	level.mw2coop_boat_seat = seat;
	self SetStance( "crouch" );
	self AllowStand( false );
	self AllowProne( false );
	self EnableWeapons();
	// Stronger for the ride (owner, 2026-11-16: "give the second player more health in the finale: he goes down, nobody can revive him in the boat and the boat
	// flips"): four times his health, and the random bullets of the enemies' boats pass him as they pass the driver (the level gives the driver
	// baseIgnoreRandomBulletDamage once the caves are behind, af_chase_zodiac). Given back at the waterfall (passenger_over_edge).
	self.mw2coop_boat_maxhealth = self.maxhealth;
	self.maxhealth = int( self.maxhealth * 4 );
	self.health = self.maxhealth;
	self.mw2coop_boat_ignore_random = isdefined( self.baseIgnoreRandomBulletDamage ) && self.baseIgnoreRandomBulletDamage;
	self.baseIgnoreRandomBulletDamage = true;
	self.IgnoreRandomBulletDamage = true;
	// he starts looking ahead over the bow, as Price does when he has nobody to shoot at
	self SetPlayerAngles( ( 0, boat.angles[ 1 ], 0 ) );
	// his camera covers a half circle, 90 degrees either way of the seat's centre, and the seat's
	// centre is turned to -15 degrees of the bow (owner, 2026-11-10; seat_center): the arc runs
	// from -105 to +75 degrees of the bow for the right pose, the mirror image for the left.
	// Measured by QA boat ("where:"): the driver, the host, sits straight behind the passenger,
	// -173 degrees of the bow, 89 units away, so he is in view when the camera is turned beyond
	// about -112 (or +126 the other way round): the arc ends well before that.
	// The body's gun follows the view as far as the pose can aim (maps\_zodiac_ai: 48 to 51
	// degrees either way of pose_center, body_aims clamps there). The poses do not aim up or
	// down, so little of that
	self PlayerLinkTo( seat, "tag_origin", 0.8, 90, 90, 20, 15 );
	self SetPlayerAngles( ( 0, boat.angles[ 1 ], 0 ) );	// ahead over the bow again once he is linked (the link eased his view toward the arc's centre)
	if ( !self HasWeapon( "uzi" ) )
	{
		self GiveWeapon( "uzi" );
		self GiveMaxAmmo( "uzi" );
	}
	if ( self GetCurrentWeapon() != "uzi" )
		self SwitchToWeapon( "uzi" );
	maps\_mw2coop::state( "boat: passenger keeps the Mini-Uzi as his active weapon (other weapons remain available)" );
	self thread body_aims( body, boat );
	maps\_mw2coop::state( "boat: " + player_name( self ) + " lies at the bow in the " + pose + " pose (" + seat_text( boat, seat.origin ) + "; Price in the " + price_pose() + " pose)" );
	for ( ;; )
	{
		wait 0.25;
		want = other_pose( price_pose() );
		if ( want == pose || isdefined( level.mw2coop_boat_over_edge ) )
			continue;
		// turn over with Price's own transition; the view rides along at the body's eyes
		trans = anim.boatanims[ pose ].trans;
		body.mw2coop_turning = true;
		body SetFlaggedAnimKnobAllRestart( "trans", trans, %body, 1, 0.2 );
		from = AngleClamp180( seat.angles[ 1 ] - boat.angles[ 1 ] );
		to = seat_center( want );
		length = GetAnimLength( trans ) - 0.3;
		for ( t = 0.05; t <= length; t += 0.05 )
		{
			seat Unlink();
			seat.origin = eye_seat( body );
			seat.angles = ( 0, boat.angles[ 1 ] + from + ( to - from ) * ( t / length ), 0 );
			seat LinkTo( boat );
			wait 0.05;
		}
		pose = want;
		body body_pose( pose );
		body.mw2coop_turning = undefined;
		wait 0.4;
		seat Unlink();
		seat.origin = seat_rest( boat, pose );
		seat.angles = ( 0, boat.angles[ 1 ] + to, 0 );
		seat LinkTo( boat );
		maps\_mw2coop::state( "boat: Price turned over, " + player_name( self ) + " too (" + pose + " pose)" );
	}
}

// Where the passenger's seat is when his pose has settled, in the boat's frame (forward, right,
// up of the boat's origin; the left pose is the mirror). It used to be measured 0.4 s after the
// pose started (eye_seat), and the body's eyes have not stopped moving by then: on a PC that
// streams the level's animations in for the first time the client's first run had his seat 12
// units too low (49 -10 4; 39 -9 16 after each checkpoint restart), inside the tube, his view
// broken (Smelt, issue 20, 2026-11-11 logs). On the QA PCs the early measure was the same every
// time, 47 -9 12, and that is the camera the owner approved (2026-11-10), so it is the constant.
seat_rest( boat, pose )
{
	side = -9;
	if ( pose == "left" )
		side = 9;
	return boat.origin + AnglesToForward( boat.angles ) * 47 + AnglesToRight( boat.angles ) * side + AnglesToUp( boat.angles ) * 12;
}

price_pose()
{
	if ( isdefined( level.price ) && isdefined( level.price.a ) && isdefined( level.price.a.boat_pose ) )
		return level.price.a.boat_pose;
	return "left";	// maps\_zodiac_ai's pose for most of the chase
}

other_pose( pose )
{
	if ( pose == "left" )
		return "right";
	return "left";
}

// The boat-relative yaw a pose aims along, as a view angle (to the left positive).
// maps\_zodiac_ai::getDesiredBoatAimYaw() has 40.5 and -36 the other way round: the AI's yaws
// (animscripts\utility::GetYawToSpot()) are to the right positive. (Taking them as view angles
// put the passenger's view 37 degrees left while his body's gun pointed 35 right.)
pose_center( pose )
{
	if ( pose == "left" )
		return 40.5;
	return -36;
}

// The centre of the passenger's camera arc, in degrees of the bow: -15 for the right pose, +15 for
// the left (see where he is linked in the seat code).
seat_center( pose )
{
	if ( pose == "left" )
		return 15;
	return -15;
}

// self: the passenger's body. A pose's aim, centred.
body_pose( pose )
{
	anims = anim.boatanims[ pose ];
	self.mw2coop_pose = pose;
	// as maps\_zodiac_ai::think() after a pose change: the aim centre alone up to the root (a
	// transition left on underneath stood the body up), then the pose's base
	self SetAnimKnobAllRestart( anims.aim.center, %body, 1, 0.2 );
	self SetAnimKnobAll( anims.base, %zodiac_actions, 1, 0.2 );
	// and the pose's idle, as maps\_zodiac_ai::enableBoatIdle() keeps on Price while he aims
	self SetAnimKnob( anims.idle, 1, 0.2 );
}

// Where the passenger's player is linked so that his crouched eyes are just in front of the
// body's face (the view at tag_eye itself would show the inside of its head); its arms and gun
// are where his own first-person gun is, which is drawn over them.
eye_seat( body )
{
	// 35 units below the eye, not 40: his camera is 5 units higher, over the tube's edge (owner,
	// 2026-11-10: higher, then "a little bit lower" than the 10 units tried first)
	return body GetTagOrigin( "tag_eye" ) + AnglesToForward( body GetTagAngles( "tag_eye" ) ) * 6 - ( 0, 0, 35 );
}

// Keep the passenger's first-person hands initialized when his third-person model is removed.
// SetModelFunc(undefined) and a fast_restart can leave the passenger without hands for a frame;
// the general sync_weapons() watcher is periodic and may run too late for cgame 1.
sync_passenger_viewmodel( passenger )
{
	driver = level.mw2coop_lead;
	if ( !isdefined( driver ) || driver == passenger )
		driver = maps\_mw2coop::other_player( passenger );
	if ( !isdefined( driver ) )
		return false;
	hands = driver GetViewModel();
	if ( hands == "" )
		return false;
	if ( passenger GetViewModel() != hands )
		passenger SetViewModel( hands );
	return true;
}

// The passenger keeps the Mini-Uzi the level has already given him. Do not equip Price's
// m4_grenadier here: it belongs to the NPC and must remain his weapon.

// self: the passenger. His body aims where he looks, as Price's aims at his target
// (maps\_zodiac_ai::updateBoatAim()).
body_aims( body, boat )
{
	self endon( "death" );
	body endon( "death" );
	boat endon( "death" );
	for ( ;; )
	{
		wait 0.05;
		if ( isdefined( body.mw2coop_turning ) )
			continue;
		anims = anim.boatanims[ body.mw2coop_pose ];
		// the AI's aim yaw: from the pose's centre, to the right positive
		aim = AngleClamp180( boat.angles[ 1 ] + pose_center( body.mw2coop_pose ) - self GetPlayerAngles()[ 1 ] );
		if ( aim < 0 )
		{
			frac = min( aim / anims.leftAimLimit, 1 );
			body SetAnimKnob( anims.aim.center, 1 - frac, 0.1 );
			body SetAnim( anims.aim.left, frac, 0.1 );
		}
		else
		{
			frac = min( aim / anims.rightAimLimit, 1 );
			body SetAnimKnob( anims.aim.center, 1 - frac, 0.1 );
			body SetAnim( anims.aim.right, frac, 0.1 );
		}
		// as updateBoatAim() does after every aim blend: the pose's base stays on
		body SetAnimKnobAll( anims.base, %zodiac_actions, 1, 0.2 );
	}
}

// self: the passenger's body. It holds his current weapon.
body_holds_weapon( player )
{
	self endon( "death" );
	player endon( "death" );
	held = "";
	for ( ;; )
	{
		weapon = player GetCurrentWeapon();
		if ( weapon != held && weapon != "none" )
		{
			if ( held != "" )
				self Detach( GetWeaponModel( held ), "tag_weapon_right" );
			self Attach( GetWeaponModel( weapon ), "tag_weapon_right" );
			held = weapon;
		}
		wait 0.25;
	}
}

// The passenger's own body again (the boat flipped or is gone).
passenger_body_back( p )
{
	if ( isdefined( level.mw2coop_boat_body ) )
		level.mw2coop_boat_body Delete();
	if ( isdefined( p.mw2coop_head ) )
		p maps\_mw2coop_bodies::give_body( maps\_mw2coop::body_model );
	SetDvar( "mw2coop_hide_names", "" );
}

seat_text( boat, at )
{
	d = at - boat.origin;
	return "seat " + int( VectorDot( d, AnglesToForward( boat.angles ) ) ) + " " + int( VectorDot( d, AnglesToRight( boat.angles ) ) ) + " " + int( VectorDot( d, AnglesToUp( boat.angles ) ) ) + " from the boat";
}

passenger()
{
	if ( !coop() )
		return undefined;
	return maps\_mw2coop::other_player( level.mw2coop_lead );
}

// --------------------------------------------------------------------------------------------
// Death in the boat

// flip_when_player_dies(), in place of the player's death: the driver going down or a scripted death.
boat_rider_down()
{
	if ( !coop() )
	{
		level.player waittill( "death" );
		return;
	}
	for ( ;; )
	{
		foreach ( player in level.players )
		{
			if ( !IsAlive( player ) || maps\_mw2coop::is_downed( player ) )
			{
				maps\_mw2coop::state( "boat: " + player_name( player ) + " is down in the boat, it flips" );
				level.mw2coop_boat_down = player;
				return;
			}
		}
		wait 0.05;
	}
}

// flip_when_player_dies(), self: the boat, with the driver on the rolling camera: the passenger
// rolls with him.
boat_flip_partner( offset_obj )
{
	p = passenger();
	if ( !isdefined( p ) || !IsAlive( p ) )
		return;
	passenger_body_back( p );
	p Unlink();
	p PlayerLinkToDelta( offset_obj, "tag_player", 1.0, 0, 0, 0, 0 );
	p PlayerSetGroundReferenceEnt( offset_obj );
}

// flip_when_player_dies(), once the boat has rolled over: in single player the player is dead and
// the game ends the mission; here nobody is.
boat_flip_done()
{
	if ( !coop() )
		return;
	wait 1;
	level thread maps\_mw2coop::mission_failed();
}

// --------------------------------------------------------------------------------------------
// Over the waterfall

// water_fall_edge(), as the boat tips over the edge: no shooting any more.
passenger_over_edge()
{
	p = passenger();
	if ( !isdefined( p ) || !IsAlive( p ) )
		return;
	level.mw2coop_boat_over_edge = true;
	p DisableWeapons();
	if ( isdefined( p.mw2coop_boat_maxhealth ) ) // his own health again after the ride
	{
		p.maxhealth = p.mw2coop_boat_maxhealth;
		if ( p.health > p.maxhealth )
			p.health = p.maxhealth;
		p.baseIgnoreRandomBulletDamage = p.mw2coop_boat_ignore_random;
		p.IgnoreRandomBulletDamage = p.mw2coop_boat_ignore_random;
		p.mw2coop_boat_maxhealth = undefined;
	}
	if ( isdefined( p.mw2coop_boat_invulnerable ) )
	{
		p notify( "mw2coop_boat_invulnerability_end" );
		p DisableInvulnerability();
		p.mw2coop_boat_invulnerable = undefined;
	}
	maps\_mw2coop::state( "boat: over the waterfall" );
}

// water_fall_edge(), when the boat is gone and the driver sinks under the water at linkent: the
// passenger sinks beside him and gets the same water on his screen.
passenger_underwater( linkent )
{
	p = passenger();
	if ( !isdefined( p ) || !IsAlive( p ) )
		return;
	if ( isdefined( p.mw2coop_boat_invulnerable ) )
	{
		p notify( "mw2coop_boat_invulnerability_end" );
		p DisableInvulnerability();
		p.mw2coop_boat_invulnerable = undefined;
	}
	right = AnglesToRight( linkent.angles );
	spot = spawn_tag_origin();
	spot.origin = linkent.origin + right * 40;
	spot.angles = linkent.angles;
	spot LinkTo( linkent );
	passenger_body_back( p );
	p Unlink();
	p PlayerLinkToDelta( spot, "tag_origin", 1, 0, 0, 0, 0 );
	p PlayRumbleOnEntity( "damage_heavy" );
	p SetWaterSheeting( 3, 3 );
}

// --------------------------------------------------------------------------------------------
// QA

// The bot cannot steer: the boat follows the river's spline for the given time, as
// rapids_scene() steers it.
qa_autopilot( seconds )
{
	boat = level.players_boat;
	boat endon( "death" );
	for ( t = 0; t < seconds; t += 0.1 )
	{
		// ahead on the river's spline (the driver's place on it is tracked as level.player's)
		if ( isdefined( level.mw2coop_lead.targ ) )
		{
			targ = maps\_vehicle_spline_zodiac::get_player_targ();
			progress = maps\_vehicle_spline_zodiac::get_player_progress();
			goal = maps\_vehicle_spline_zodiac::get_position_from_spline_unlimited( targ, progress + 700, 0 );
			boat VehicleDriveTo( ( goal[ 0 ], goal[ 1 ], boat.origin[ 2 ] ), 75 );
		}
		else if ( isdefined( level.enemy_boat ) )
			boat VehicleDriveTo( level.enemy_boat.origin, 75 );
		wait 0.1;
	}
}
