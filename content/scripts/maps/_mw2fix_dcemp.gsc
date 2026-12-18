// Fixes of the game's own bugs in Second Sun (maps/dcemp_code.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*.

// dcemp_code::street_hide_moment(): the Beretta goes only into a free primary slot (the game gave it as a third weapon).
give_beretta( player )
{
	if ( player HasWeapon( "Beretta" ) )
		return;
	if ( player GetWeaponsListPrimaries().size >= 2 )
		return;
	player GiveWeapon( "Beretta" );
}
