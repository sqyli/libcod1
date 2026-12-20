// MIN_SNAPS=150 MAP=mp_carentan PROBE_ALLOW=bombzone PROBE_GSC=tests/probe_lookat.gsc tests/sv_testclients.sh:
// appended to the test mod's dm.gsc and started from main(). Lookat: bot1 aimed at S&D's bomb
// trigger (its trigger_lookat kept in dm, moved in front of it, now and then out of sight):
// isLookingAt and the trigger's notifies logged, the snapshots compared while the spectators follow.
// StuckInClient: bot0 dropped next to and then right on bot1; with a spectator connected (slot 0,
// not playing) the original's search ends at it and nobody is pushed (both servers). NOSPEC=1 would
// push them, but test clients without a human client differ already (STATUS Deferred).
probe()
{
	logprint("probe: start\n");
	t = getent("bombtrigger", "targetname");
	if(isdefined(t))
		logprint("probe: lookat " + t.classname + " " + t.origin + "\n");
	m = getentarray("bombzone_B", "targetname");
	for(i = 0; i < m.size; i++)
		logprint("probe: zone " + m[i].classname + " " + m[i].origin + "\n");
	while(gettime() < 36000)
		wait 0.05;
	for(;;)
	{
		players = getentarray("player", "classname");
		for(i = 0; i < players.size; i++)
			if(players[i].sessionstate == "playing")
			{
				if(players[i].name == "bot1")
					p = players[i];
				else if(players[i].name == "bot0")
					q = players[i];
			}
		if(isdefined(p) && isdefined(q))
			break;
		wait 0.05;
	}
	logprint("probe: both playing\n");
	// absolute spots (a test client's first frames after spawning differ without a human client:
	// STATUS Deferred), bot0 dropped next to and then right on bot1
	o = (376, 1296, 8.125);
	for(i = 0; i < 6; i++)
	{
		p setorigin(o);
		if(i & 1)
			q setorigin(o);
		else
			q setorigin(o + (6 + i, 4, 0));
		for(k = 0; k < 12; k++)
		{
			wait 0.05;
			logprint("probe: stuck " + i + " " + k + " " + p.origin + " " + q.origin + "\n");
		}
	}
	if(!isdefined(t))
		return;
	t thread probe_triggered();
	for(i = 0; i < 40; i++)
	{
		if(!isdefined(p))
			break;
		f = anglestoforward((0, (i % 8) * 45, 0));
		eye = p.origin + (0, 0, 60);
		if(i % 5 == 4)
			t.origin = eye + (f[0] * 48, f[1] * 48, 0) + (0, 0, 300); // out of sight: not looked at
		else
			t.origin = eye + (f[0] * 48, f[1] * 48, -10);
		p setplayerangles(vectortoangles(t.origin - eye));
		wait 0.1;
		logprint("probe: look " + i + " " + p islookingat(t) + " " + t.origin + " " + p.origin + "\n");
	}
	logprint("probe: done\n");
}

probe_triggered()
{
	for(n = 1;; n++)
	{
		self waittill("trigger", who);
		logprint("probe: triggered " + n + " by " + who.name + " at " + gettime() + "\n");
	}
}
