// Fixes of the game's own bugs in Endgame (maps/af_chase_knife_fight_code.gsc.fix.patch). Loaded in every session, single player too:
// nothing here may use maps\_mw2coop*.
#include maps\_utility;
#include common_scripts\utility;

// The second subtitle of Shepherd's first line in the gun monologue ("...and the world just watched"). Its sound,
// afchase_shp_fiveyearsago_b, is the line's own file at 1 % volume and only carries the subtitle. The game started it 7.5 s into
// the line, where the English voice says those words (7.3 s). The Russian voice says them at 4.5 s, so the subtitle came 3 s late.
// self: Shepherd. start_time: the scene's start (scene_gun_monologue_dialogue); the line starts 5.7 s after it.
// The carrier is spawned and deleted at the same times in every language: in a network game whose two PCs have other languages only
// the sound's start differs, and a sound is no part of the state the two games compare (entity numbers, health, positions). The
// language comes from the mod's DLL (mw2coop_lang: loc_language, which a co-op session's scripts cannot read), and the DLL leaves that dvar out of the
// comparison (src/control.c, src/netwatch.c nw_private_dvar).
gloat_subtitle_b( start_time )
{
	org = Spawn( "script_origin", self.origin );
	org.angles = self.angles;
	org LinkTo( self );
	at = 7.5;
	if ( GetDvarInt( "mw2coop_lang" ) == 6 )	// Russian (loc_language 6)
		at = 4.7;
	wait_for_buffer_time_to_pass( start_time, 5.7 + at );
	org PlaySound( "afchase_shp_fiveyearsago_b" );
	wait_for_buffer_time_to_pass( start_time, 5.7 + 7.5 + 10.5 );	// the English one has played out too (the sound is the whole 9.9 s line)
	org Delete();
}

// The knife pull: every press of Use counts, however quick (player_pulls_out_knife). The scene looked at the button every 0.05 s and counted a
// press when it was down and had been up the time before; a fast hand lets the key up for less than that, the scene never saw it up, and the
// presses ran together into one: the faster the player pressed, the less the knife moved, until he died (both builds;
// https://steamcommunity.com/app/10180/discussions/0/802345853100556272/ and others). Now the key's own commands are counted
// beside it, +activate and a pad's +usereload, as the server hears them from each player's PC (in a network game both PCs the same). The two
// counts see the same presses, so the higher one is the number of presses so far.
// self: the scene's press record (level.occumulator), new for each of the two pulls.
pull_count_commands()
{
	self endon( "stop" );
	player = level.player;
	if ( isdefined( level.mw2coop_lead ) )	// in a co-op campaign the player who has the scene
		player = level.mw2coop_lead;
	self.use_seen = 0;
	self.use_commands = 0;
	self.use_counted = 0;
	if ( !isdefined( player.mw2fix_use_notify ) )
	{
		player.mw2fix_use_notify = true;
		player NotifyOnPlayerCommand( "mw2fix_use", "+activate" );
		player NotifyOnPlayerCommand( "mw2fix_use", "+usereload" );
	}
	for ( ;; )
	{
		player waittill( "mw2fix_use" );
		self.use_commands++;
	}
}

// self: as above. seen: the scene saw a new press itself. Is there a press that has not moved the knife yet? One each time the scene looks (20 a second).
pull_new_press( seen )
{
	if ( seen )
		self.use_seen++;
	presses = self.use_seen;
	if ( self.use_commands > presses )
		presses = self.use_commands;
	if ( self.use_counted >= presses )
		return false;
	self.use_counted++;
	return true;
}
