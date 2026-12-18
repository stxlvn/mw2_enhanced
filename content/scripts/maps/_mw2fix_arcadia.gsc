// Fixes of the game's own bugs in Exodus (maps/arcadia_code.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*.
#include common_scripts\utility;
#include maps\_utility;
#include maps\_anim;

// arcadia_code::evac_chopper_1(): the scripted RPG at the evac helicopter, steered by a missile attractor on it. The attractor
// pulls every missile in its reach (1.2 x the RPG's distance), and the game never took it away: after the hit the falling wreck
// went on pulling the players' rockets. It is the game's own attractor while the scripted rocket flies (the hit stays as it
// was), and it goes once the helicopter is hit, the rocket is gone, or 5 s have passed. Lockstep-safe: only game state.
evac_rpg( chopper, rpg, reach )
{
	attractor = Missile_CreateAttractorEnt( chopper, 100000, reach );
	missile = MagicBullet( "rpg_straight", rpg.origin, chopper.origin );
	level.mw2fix_arcadia_rpg = missile;	// (for the QA scenario exodusrpg)
	flying = isdefined( missile );
	for ( t = 0; t < 100; t++ )
	{
		wait 0.05;
		if ( !isdefined( chopper ) )
			return;	// (a freed entity's attractors are freed with it: the slot may be someone else's now)
		if ( !isalive( chopper ) || ( flying && !isdefined( missile ) ) )
			break;
	}
	Missile_DeleteAttractor( attractor );
	level.mw2fix_arcadia_attractor_gone = GetTime();
}

// arcadia_code::zpu_death_gunner(): the AA gunner shot on his gun was left alive in a dead pose. He dies in it: no death
// animation, no ragdoll (the game's own way, af_caves_anim::kill_me).
zpu_gunner_dies( zpu, gunner )
{
	zpu thread anim_loop_solo( gunner, "death_idle", "stop_death_loop", "tag_driver" );
	wait 0.05;
	if ( !isalive( gunner ) )
		return;
	gunner.a.nodeath = true;
	gunner.allowdeath = true;
	gunner.diequietly = true;
	gunner kill();
}
