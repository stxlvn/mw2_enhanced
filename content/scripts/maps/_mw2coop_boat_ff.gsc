// mw2coop: Endgame (af_chase), the mission's own damage rule for two players, started from maps\_mw2coop::main() on every load of the level. Kept
// apart from maps\_mw2coop_boat, which names the level's own scripts (maps\_vehicle_spline_zodiac in its QA autopilot): maps\_mw2coop is
// compiled on every level, so whatever it names is compiled on every level too, and a name of an Endgame script there stopped every other co-op level
// from loading ("Could not find script 'maps/_vehicle_spline_zodiac'", found 2026-11-30 after 2c48c28). This file names only the common scripts and
// maps\_mw2coop.
#include common_scripts\utility;
#include maps\_utility;

coop()
{
	return maps\_mw2coop::is_campaign_coop() && isdefined( level.player2 );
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
