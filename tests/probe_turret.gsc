// tests/sv_testclients.sh PROBE_GSC=tests/probe_turret.gsc: appended to the test mod's dm.gsc and
// started from main(). bot1 (the player the spectators follow) is put behind one of harbor's MG42s
// and mounts it (useby: turret_use); its random usercmds (fire, prone, walk) then work the gun:
// the aim within the arcs (angles2; the view swept past them), the user placed by the turret
// anims, shots. Every snapshot
// compared; the gun's angles and the user's origin also logged.
probe()
{
	logprint("probe: start\n");
	mgs = getentarray("misc_mg42", "classname");
	logprint("probe: " + mgs.size + " mg42s\n");
	while(gettime() < 36000) // the spectators compare from ~34 s (when both follow bot1)
		wait 0.05;
	for(;;)
	{
		players = getentarray("player", "classname");
		for(i = 0; i < players.size; i++)
			if(players[i].name == "bot1" && players[i].sessionstate == "playing")
				p = players[i];
		if(isdefined(p))
			break;
		wait 0.05;
	}
	if(!mgs.size)
		return;
	mg = mgs[0];
	logprint("probe: mg at " + mg.origin + " " + mg.angles + "\n");
	f = anglestoforward(mg.angles);
	p setorigin(mg.origin + (f[0] * -40, f[1] * -40, 0));
	p setplayerangles(mg.angles);
	wait 0.5;
	mg useby(p);
	logprint("probe: used\n");
	for(i = 0; i < 80; i++)
	{
		wait 0.1;
		if(!isdefined(p))
			break;
		// the view swept past both yaw arcs and up and down: the aim's limits and turn speed
		p setplayerangles(mg.angles + ((i % 9) * 8 - 30, (i % 16) * 12 - 90, 0));
		logprint("probe: " + i + " " + mg.angles + " " + p.origin + " " + p.angles + "\n");
	}
	logprint("probe: done\n");
}
