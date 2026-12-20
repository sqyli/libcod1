// tests/sv_testclients.sh PROBE_GSC=tests/probe_scr.gsc: appended to the test mod's dm.gsc and started
// from main(). Next to bot1 (the player the spectators follow; bot0 stays a spectator): script movers (moveto/rotateto with
// accel and decel, rotatevelocity, movegravity, rotatepitch), a model linked to bot1's
// tag_weapon_right, placespawnpoint, setnormalhealth, obituary, sound fades (server commands), weapons
// dropped at its feet and ahead (cursor hints); every snapshot compared.
probe()
{
	logprint("probe: start\n");
	precacheModel("xmodel/barrel_black1");
	logprint("probe: precached\n");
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
	logprint("probe: bot1 playing\n");
	wait 3;
	o = p.origin;
	a = probe_model(o + (64, 0, 0));
	a moveto(o + (264, 40, 90), 3, 1, 1);
	b = probe_model(o + (-64, 0, 0));
	b rotatevelocity((30, 90, 45), 6, 1.5, 2);
	c = probe_model(o);
	c linkto(p, "tag_weapon_right", (4, 0, 8), (0, 90, 0));
	d = probe_model(o + (0, 64, 32));
	d placespawnpoint();
	e = probe_model(o + (0, -64, 0));
	e rotateto((45, 170, -20), 2.5, 0.5, 0.7);
	e movegravity((40, 10, 300), 3);
	p setnormalhealth(0.37);
	wait 3.5;
	a moveto(o + (64, 0, 0), 2.2, 0.3, 1.1);
	a rotatepitch(270, 2, 0.5, 0.5);
	b rotatevelocity((0, -200, 0), 3);
	obituary(p, p, "kar98k_mp", "MOD_RIFLE_BULLET");
	// server commands (in the snapshot log): fade times at the ms edges
	soundfade(0.5, 2.3335); // a later command of the same kind replaces a pending one: each kind's last one shows
	soundfade(0.37, 0.0115);
	musicstop(1.0005);
	musicstop(0.0105);
	ambientplay("ambient_mp_harbor", 0.0125);
	ambientstop(0.0175);
	iprintln("probe ", 1.5, " ", 0.1);
	// weapons at bot1's feet and ahead of it: item cursor hints, lookat
	f = anglestoforward(p.angles);
	w1 = spawn("mpweapon_mp40", p.origin + (0, 0, 8)); // items are named by the weapon file's radiantName
	w2 = spawn("mpweapon_thompson", p.origin + (f[0] * 40, f[1] * 40, 8));
	w3 = spawn("mpweapon_mp44", p.origin + (f[0] * 90, f[1] * 90, 40));
	w4 = spawn("weapon_mp40_mp", p.origin); // no such class: a runtime error, the script runs on (both)
	wait 2.5;
	if(isdefined(p))
		p setnormalhealth(0.913);
	c unlink();
	c moveto(o + (0, 0, 120), 1.5, 0.75, 0.75);
	logprint("probe: done\n");
}

probe_model(org)
{
	m = spawn("script_model", org);
	m setmodel("xmodel/barrel_black1");
	return m;
}
