// Fixes of the game's own bugs in The Hornet's Nest (maps/favela_escape.gsc.fix.patch). Loaded in every session, single
// player too: nothing here may use maps\_mw2coop*.

// The unarmed solo run after the fall: a leftover weapon pickup at the wake-up spot (no script uses it).
remove_recovery_weapon()
{
	weapon = GetEnt( "bigjump_recovery_weapon_template", "targetname" );
	if ( isdefined( weapon ) )
		weapon delete();
}
