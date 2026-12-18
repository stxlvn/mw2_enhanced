// Fixes of the game's own bugs in S.S.D.D. (maps/trainer.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*.

// trainer.gsc::accuracy_bonus(): the ammo (reserve + magazine) of every player's primaries, any number of them.
pit_ammo()
{
	total = 0;
	foreach ( player in level.players )
	{
		weapons = player GetWeaponsListPrimaries();
		foreach ( weapon in weapons )
			total += player GetWeaponAmmoStock( weapon ) + player GetWeaponAmmoClip( weapon );
	}
	return total;
}
