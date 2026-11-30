// The partner's distance, and a mark while he is down (owner 2026-11-23, the night list: "an arrow to the partner at the screen's edge with the distance, when he
// is not seen; a mark of its own when he is down and needs reviving"), and the marker wheel's partner orders ("on me", "need ammo").
//
// The arrow itself is the game's: maps\_coop gives each player a waypoint of the other (friendlyIcon: the co-op player marker, pinned to the screen's edge and
// shown only while he is off the screen; the health icon while he is down), and while he is down the game writes "Partner down" with the bleed-out time in
// the middle. The distance in metres is drawn on that icon by the game's own waypoint text (src/markers.c, owner 2026-11-24: "put the distance on the
// markers that are there, rather than build extra things"); the edge lines this file drew before ("< 13 m", "13 m >", "13 m behind", "Down: 13 m") are gone.
#include common_scripts\utility;
#include maps\_utility;

partner_precache()
{
	PrecacheString( &"MW2COOP_AMMO_GIVE_HINT" );
	PrecacheString( &"MW2COOP_AMMO_GIVEN" );
	PrecacheString( &"MW2COOP_AMMO_NONE" );
	PrecacheString( &"MW2COOP_COME_NOT_NOW" );
}

init()
{
	if ( GetDvar( "coop" ) != "1" )
		return;
	for ( t = 0; t < 600 && ( !isdefined( level.players ) || level.players.size < 2 ); t++ )
		wait 0.05;
	if ( !isdefined( level.players ) || level.players.size < 2 )
		return;
	foreach ( player in level.players )
	{
		player thread ammo_offer();
		player thread icon_near();
	}
}

// The partner's marker goes while he is near (owner 2026-11-26: "closer than 5 metres, no distance and the marker disappears"): maps\_coop's friendlyIcon,
// with the distance src/markers.c draws on it, is hidden (alpha 0) on this player's screen while the eyes are under 5 m apart, and comes back past 5.3 m (no
// flicker at the border) if the game shows it (coop_show_constant_icon, as maps\_coop::player_setup_icon does). Set at the end of each frame: the icon's flash
// when the partner fires or is hit (FriendlyHudIcon_FlashIcon) builds it anew with alpha 1 within the frame. self: the player whose screen shows it.
icon_near()
{
	self endon( "death" );
	level endon( "mw2coop_level_end" );
	other = get_other_player( self );
	near = false;
	for ( ;; )
	{
		wait 0.05;
		waittillframeend;
		if ( !isdefined( self.friendlyIcon ) || !isdefined( other ) )
			continue;
		d = Distance( self GetEye(), other GetEye() );
		if ( d < 196.85 || ( near && d < 208.7 ) )	// 5 m, back past 5.3 m (inches)
		{
			self.friendlyIcon.alpha = 0;
			near = true;
		}
		else if ( near )
		{
			near = false;
			if ( ( !flag_exist( "coop_show_constant_icon" ) || flag( "coop_show_constant_icon" ) ) && !isdefined( self.noFriendlyHudIcon ) )
				self.friendlyIcon.alpha = 1;
		}
	}
}

// a line on this player's screen only, for 2.5 s (iPrintLnBold shows on both)
tell( text )
{
	self notify( "mw2coop_tell" );
	self endon( "mw2coop_tell" );
	if ( isdefined( self.mw2coop_tell_hud ) )
		self.mw2coop_tell_hud Destroy();
	h = NewClientHudElem( self );
	h.horzAlign = "center";
	h.vertAlign = "middle";
	h.alignX = "center";
	h.alignY = "middle";
	h.y = 60;
	h.font = "default";
	h.fontscale = 1.4;
	h.alpha = 1;
	h.hidewheninmenu = true;
	h SetText( text );
	self.mw2coop_tell_hud = h;
	wait 2.5;
	h FadeOverTime( 0.5 );
	h.alpha = 0;
	wait 0.5;
	h Destroy();
	self.mw2coop_tell_hud = undefined;
}

name_of( player )
{
	if ( isdefined( level.player2 ) && player == level.player2 )
		return "Bravo";
	return "Alpha";
}

is_down( player )
{
	return player ent_flag_exist( "coop_downed" ) && player ent_flag( "coop_downed" );
}

// ---- "on me" (the marker wheel, maps\_mw2coop_ping::wheel_ping): the partner is brought beside the caller (owner 2026-11-23: a call by hand outside the
// story's scenes; the automatic one only follows a partner five checkpoints behind, and a player stuck where the game cannot follow, as after the drop in
// Favela, stays stuck). Not while either is down, rides or is held by a scene (linked), not where the mod hides the partner's marker (a scene's flag
// coop_show_constant_icon), not where a level turns the leash off, and not for a partner who is already near (8 m).
come_allowed( other )
{
	if ( !isdefined( other ) || !IsAlive( other ) || !IsAlive( self ) )
		return false;
	if ( is_down( self ) || is_down( other ) || self IsLinked() || other IsLinked() )
		return false;
	if ( isdefined( level.mw2coop_no_leash ) && level.mw2coop_no_leash )
		return false;
	if ( flag_exist( "coop_show_constant_icon" ) && !flag( "coop_show_constant_icon" ) )
		return false;
	return Distance( self.origin, other.origin ) > 320;
}

come_to()
{
	other = get_other_player( self );
	if ( !self come_allowed( other ) )
	{
		if ( isdefined( other ) && Distance( self.origin, other.origin ) > 320 )
			self thread tell( &"MW2COOP_COME_NOT_NOW" );
		maps\_mw2coop_ping::log_line( "come: player " + maps\_mw2coop_ping::player_n( self ) + " called, not now" );
		return;
	}
	wait 0.5;	// (the line and the voice first)
	moved = other maps\_mw2coop::teleport_to_partner_when_safe( self, 4 );	// (beside him on his floor with a clear line, or nothing while he is not on the ground)
	maps\_mw2coop_ping::log_line( "come: player " + maps\_mw2coop_ping::player_n( self ) + " called the partner over: " + moved + ", level time " + GetTime() );
}

// ---- ammo for the partner (owner 2026-11-23): a player who asked for ammo on the wheel ("need ammo", the last 30 s), or whose weapon has less than a
// magazine left in reserve, can be given some: the partner looks at him close by and presses Use ("Press [Use] to give ammo" on the partner's screen). The
// giver gives one magazine of his own weapon's reserve, the other gets one magazine of his own weapon. Not while either is down, rides, or holds no weapon.
//
// The hint is the mod's own line on the giver's screen, not a usable entity (Vlad's report 2026-11-30: "Press F to give ammo" came too often, got in the way
// of weapon pickups, and showed when nothing could be given; a mission was nearly lost over it). Until then a usable entity rode on the needy player's chest,
// and the game shows a usable entity's hint to every player who looks at it within reach, the needy player himself too: looking down at a weapon on the
// ground he saw "give ammo" on his own chest, and his Use went to it instead of the pickup; his partner saw it with an empty reserve too. Now the line shows
// only to a partner who has a magazine to give (ammo_can_give), within reach (128 units, the game's use radius) with the cross hair on the needy player's
// body and a clear line to it, and not while a weapon, a claymore or an ammo cache lies near his cross hair within reach (the game's own pickup hint and its
// Use come first). His Use press then gives. Nothing takes the Use key from the game any more.
// a gun's bullets are what is shared: a rifle, a sniper rifle, a machine gun, an SMG, a shotgun or a pistol in the hands (the game's weapon classes); not a
// launcher, C4, a grenade launcher or a riot shield (the owner's log of 2026-11-26: a magazine of a rifle given for "10 of c4")
ammo_weapon( w )
{
	if ( !isdefined( w ) || w == "none" || WeaponInventoryType( w ) != "primary" )
		return false;
	c = WeaponClass( w );
	return c == "rifle" || c == "sniper" || c == "mg" || c == "smg" || c == "spread" || c == "pistol";
}

ammo_needed()
{
	w = self GetCurrentWeapon();
	if ( !ammo_weapon( w ) || is_down( self ) || self IsLinked() )
		return false;
	stock = self GetWeaponAmmoStock( w );
	if ( stock >= WeaponMaxAmmo( w ) )
		return false; // (a full reserve takes nothing: asked or not, no offer; QA 2026-11-24: a full partner's "need ammo" cost the giver a magazine for nothing)
	if ( isdefined( self.mw2coop_ammo_asked ) && GetTime() - self.mw2coop_ammo_asked < 30000 )
		return true;
	clip = WeaponClipSize( w );
	return clip > 0 && stock < clip;
}

// self: a player who could give; he has a magazine of his current weapon's reserve to spare
ammo_can_give()
{
	if ( !IsAlive( self ) || is_down( self ) || self IsLinked() )
		return false;
	w = self GetCurrentWeapon();
	if ( !ammo_weapon( w ) )
		return false;
	clip = WeaponClipSize( w );
	return clip > 0 && self GetWeaponAmmoStock( w ) >= clip;
}

// self: the giver; his cross hair is on the other player's body (a line from his feet to his eyes, 16 units round it) within 128 units, with a clear line
ammo_looks_at( other )
{
	eye = self GetEye();
	dir = AnglesToForward( self GetPlayerAngles() );
	foot = other.origin + ( 0, 0, 8 );
	top = other GetEye();
	for ( i = 0; i <= 6; i++ )
	{
		p = foot + ( top - foot ) * ( i / 6.0 );
		v = p - eye;
		along = VectorDot( v, dir );
		if ( along <= 0 || along > 128 )
			continue;
		if ( Length( v - dir * along ) < 16 )
			return SightTracePassed( eye, p, false, self );
	}
	return false;
}

// self: the giver; a weapon, a claymore or an ammo cache lies within 128 units of his eyes and 30 degrees of his cross hair, so the game's own pickup hint
// is up and his Use is the pickup's (the item list of maps\_mw2coop_ping::item_near)
ammo_item_in_view()
{
	eye = self GetEye();
	dir = AnglesToForward( self GetPlayerAngles() );
	list_e = GetEntArray();
	foreach ( e in list_e )
	{
		if ( !isdefined( e ) || !isdefined( e.classname ) )
			continue;
		if ( !( ( e.classname.size > 7 && GetSubStr( e.classname, 0, 7 ) == "weapon_" ) || e.classname == "script_model_pickup_claymore" || ( isdefined( e.targetname ) && e.targetname == "ammo_cache" ) ) )
			continue;
		v = e.origin - eye;
		d = Length( v );
		if ( d < 128 && VectorDot( v, dir ) > 0.866 * d )
			return true;
	}
	return false;
}

// the hint on this player's screen only, where the game draws its own use hints
ammo_hint( on )
{
	if ( !on )
	{
		if ( isdefined( self.mw2coop_ammo_hint ) )
			self.mw2coop_ammo_hint Destroy();
		self.mw2coop_ammo_hint = undefined;
		return;
	}
	if ( isdefined( self.mw2coop_ammo_hint ) )
		return;
	h = NewClientHudElem( self );
	h.horzAlign = "center";
	h.vertAlign = "middle";
	h.alignX = "center";
	h.alignY = "middle";
	h.y = 60;
	h.font = "default";
	h.fontscale = 1.4;
	h.alpha = 1;
	h.hidewheninmenu = true;
	h.hidewhendead = true;
	h SetText( &"MW2COOP_AMMO_GIVE_HINT" );
	self.mw2coop_ammo_hint = h; // (QA wheelnew)
}

// self: a player who may give his partner ammo; the hint and his Use press
ammo_offer()
{
	self endon( "death" );
	self thread ammo_offer_end();
	other = get_other_player( self );
	needy = false;
	held = true;	// (a Use held from before the hint gives nothing)
	item_at = -1000;
	item = false;
	for ( ;; )
	{
		wait 0.05;
		if ( !isdefined( other ) || isdefined( self.mw2coop_ammo_off ) )
		{
			self ammo_hint( false );
			continue;
		}
		need = IsAlive( other ) && other ammo_needed();
		if ( need != needy )
		{
			needy = need;
			ow = other GetCurrentWeapon();
			if ( !isdefined( ow ) )
				ow = "undefined";
			stock = "";
			if ( ow != "none" && ow != "undefined" )
				stock = ", reserve " + other GetWeaponAmmoStock( ow ) + ", clip size " + WeaponClipSize( ow ) + ", class " + WeaponClass( ow );
			maps\_mw2coop_ping::log_line( "ammo: player " + maps\_mw2coop_ping::player_n( other ) + " can be given ammo: " + need + " (" + ow + stock + "), level time " + GetTime() );
		}
		show = need && self ammo_can_give() && self ammo_looks_at( other );
		if ( show )
		{
			if ( GetTime() - item_at >= 250 )	// (the entity list four times a second, and only while the rest holds)
			{
				item_at = GetTime();
				item = self ammo_item_in_view();
			}
			show = !item;
		}
		pressed = self UseButtonPressed();
		if ( show && pressed && !held )
		{
			self ammo_hint( false );
			give_ammo( self, other );
			wait 1;
			held = true;
			continue;
		}
		self ammo_hint( show );
		held = pressed;
	}
}

// no hint left over once the level ends (a mission failure)
ammo_offer_end()
{
	self endon( "death" );
	level waittill( "mw2coop_level_end" );
	self.mw2coop_ammo_off = true;
	self ammo_hint( false );
}

// the giver gives the taker one magazine (QA wheelnew calls it directly too)
give_ammo( giver, taker )
{
	if ( !isdefined( giver ) || !isdefined( taker ) || !IsPlayer( giver ) || giver == taker || is_down( giver ) || giver IsLinked() )
		return false;
	gw = giver GetCurrentWeapon();
	tw = taker GetCurrentWeapon();
	if ( !ammo_weapon( gw ) || !ammo_weapon( tw ) )
		return false;
	gclip = WeaponClipSize( gw );
	tclip = WeaponClipSize( tw );
	have = giver GetWeaponAmmoStock( gw );
	if ( gclip <= 0 || tclip <= 0 || have < gclip )
	{
		giver thread tell( &"MW2COOP_AMMO_NONE" );
		return false;
	}
	// the taker gets what fits in his reserve, up to a magazine, and the giver gives that share of one of his (rounded up)
	room = WeaponMaxAmmo( tw ) - taker GetWeaponAmmoStock( tw );
	if ( room <= 0 )
		return false; // (full: the offer goes away with ammo_needed)
	got = tclip;
	if ( got > room )
		got = room;
	cost = gclip;
	if ( got < tclip )
		cost = int( ( gclip * got + tclip - 1 ) / tclip );
	giver SetWeaponAmmoStock( gw, have - cost );
	taker SetWeaponAmmoStock( tw, taker GetWeaponAmmoStock( tw ) + got );
	taker.mw2coop_ammo_asked = undefined;
	iPrintLn( &"MW2COOP_AMMO_GIVEN", name_of( giver ), name_of( taker ) );
	if ( SoundExists( "weap_pickup" ) )
	{
		giver PlayLocalSound( "weap_pickup" );
		if ( !GetDvarInt( "mw2coop_native_split" ) )	// (one PC in the split screen: once)
			taker PlayLocalSound( "weap_pickup" );
	}
	maps\_mw2coop_ping::log_line( "ammo: " + name_of( giver ) + " gave " + cost + " of " + gw + " (" + have + " left before), " + name_of( taker ) + " got " + got + " of " + tw + " (" + taker GetWeaponAmmoStock( tw ) + " now), level time " + GetTime() );
	return true;
}
