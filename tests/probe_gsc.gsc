// tests/sv_testclients.sh PROBE_GSC=tests/probe_gsc.gsc: GSC semantics on both servers, each result a
// "probe:" line in games_mp.log (compared). One thread per question: a runtime error ends only that
// line's thread (developer 0: the failed instruction gives undefined and the script runs on).
probe()
{
	wait 1;
	thread p_argorder();
	thread p_assign_noret();
	thread p_notify_fewer();
	thread p_waittillmatch();
	thread p_method_nonobject();
	thread p_switch_error();
	thread p_float_eq();
	thread p_numbers();
	thread p_strings();
	thread p_vectors();
	thread p_arrays();
	thread p_bool();
	wait 2;
	logprint("probe: end\n");
}

say(a, b, c, d)
{
	s = "probe:";
	if(isdefined(a)) s = s + " " + a; else s = s + " U";
	if(isdefined(b)) s = s + " " + b; else s = s + " U";
	if(isdefined(c)) s = s + " " + c; else s = s + " U";
	if(isdefined(d)) s = s + " " + d; else s = s + " U";
	logprint(s + "\n");
}

note(x)
{
	level.order = level.order + x;
	return x;
}

three(a, b, c)
{
	return a + b + c;
}

noret()
{
}

p_argorder()
{
	level.order = "";
	r = three(note("a"), note("b"), note("c"));
	say("argorder", level.order, r);
	level.order = "";
	r = note("x") + note("y");
	say("binorder", level.order, r);
}

p_assign_noret()
{
	s = spawnstruct();
	s.k = 1;
	s.k = noret();
	say("struct_noret", isdefined(s.k));
	a = [];
	a[0] = 1;
	a[1] = 2;
	a[0] = noret();
	say("array_noret", a.size, isdefined(a[0]));
	a[1] = undefined;
	say("array_undef", a.size, isdefined(a[1]));
}

waiter(ev)
{
	self waittill(ev, x, y, z);
	say("waittill", x, y, z);
}

p_notify_fewer()
{
	s = spawnstruct();
	s thread waiter("e1");
	wait 0.05;
	s notify("e1", 1);
	wait 0.05;
	s thread waiter("e2");
	wait 0.05;
	s notify("e2", 1, 2, 3, 4);
}

matcher(ev, v)
{
	self waittillmatch(ev, v);
	say("matched", ev, v);
}

p_waittillmatch()
{
	s = spawnstruct();
	s thread matcher("m1", "Abc");
	s thread matcher("m2", 1);
	s thread matcher("m3", "1");
	s thread matcher("m4", 1.0);
	wait 0.05;
	s notify("m1", "abc");
	s notify("m1", "Abc");
	s notify("m2", "1");
	s notify("m3", 1);
	s notify("m4", 1);
	wait 0.1;
	say("matchdone");
}

p_method_nonobject()
{
	x = 5;
	x notify("foo");
	say("notify_on_int");
	y = undefined;
	y notify("foo");
	say("notify_on_undef");
}

p_switch_error()
{
	s = spawnstruct();
	switch(s.missing.deeper)
	{
	case 1:
		say("switch", "case1");
		break;
	case "x":
		say("switch", "casex");
		break;
	default:
		say("switch", "default");
		break;
	}
	say("switch", "after");
}

p_float_eq()
{
	say("feq", 0.1 + 0.2 == 0.3, 1.0000001 == 1, 1.00001 == 1);
	say("feq2", 1 == 1.0, 0.5 == 0.50001, 0.0 == -0.0);
	say("fne", 0.1 + 0.2 != 0.3, 1.0000001 != 1);
	say("flt", 1.0000001 < 1.0000002, 0.3 < 0.1 + 0.2);
}

p_numbers()
{
	say("intdiv", 7 / 2, -7 / 2, 7 % 3, -7 % 3);
	say("fdiv", 7.0 / 2, 1 / 3.0, 2.5 * 2, 10 - 0.25);
	say("bits", 6 & 3, 6 | 3, 6 ^ 3, 1 << 4);
	say("shift", 256 >> 2, -8 >> 1, ~5, 2147483647 + 1);
	say("fstr", 1.5, 0.1, 0.00001, 123456789.0);
	say("fstr2", 1.0, 100.0, -0.5, 10000000000.0);
}

p_strings()
{
	s = "Hello";
	say("str", s.size, s[1], s + 5, 5 + s);
	say("strcmp", "a" == "A", "abc" == "abc", "10" == 10, "a" < "b");
}

p_vectors()
{
	v = (1, 2, 3);
	say("vec", v, v + (1, 1, 1), v * 2, v[1]);
	say("vecops", vectornormalize((3, 4, 0)), length((3, 4, 0)), distance((0, 0, 0), (1, 1, 1)), vectordot((1, 2, 3), (4, 5, 6)));
	say("angles", vectortoangles((1, 1, 1)), anglestoforward((30, 45, 0)), anglestoright((30, 45, 10)), anglestoup((30, 45, 10)));
	say("vec_eq", (1, 2, 3) == (1, 2, 3), (1, 2, 3) == (1, 2, 3.0000001), (0, 0, 0) != (0, 0, 0.001));
}

p_arrays()
{
	a = [];
	a["x"] = 1;
	a[3] = 2;
	a[0] = 3;
	say("keys", a.size, isdefined(a["x"]), isdefined(a[1]));
	b = a;
	b[5] = 9;
	say("copy", a.size, b.size, isdefined(a[5]));
}

p_bool()
{
	say("bool", !0, !1, !"", !"a");
	say("andor", 0 || 2, 3 && 0, true + 1, false);
	u = undefined;
	if(isdefined(u) && u.x)
		say("shortcircuit", "evaluated");
	else
		say("shortcircuit", "skipped");
}
