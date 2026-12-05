// The clock, checked without printing it: two processes can never agree on a wall-clock string, but
// they can agree on what the clock MEANS. DateTime.Now must be Local, UtcNow Utc, and
// Now.ToUniversalTime() must land on UtcNow -- which is exactly what a Now that answers UTC fields
// under a Local Kind gets wrong (measured: a 5-hour error on a UTC-5 host, invisible to any test that
// only printed the two values).
using System;

class P
{
	static int ran, failed;

	static void Check (bool c, string what)
	{
		ran++;
		if (!c) {
			failed++;
			Console.WriteLine ("fail: {0}", what);
		}
	}

	static void Main ()
	{
		DateTime n = DateTime.Now;
		DateTime u = DateTime.UtcNow;

		Check (n.Kind == DateTimeKind.Local, "Now has Kind.Local");
		Check (u.Kind == DateTimeKind.Utc, "UtcNow has Kind.Utc");
		Check (n.ToUniversalTime ().Kind == DateTimeKind.Utc, "Now.ToUniversalTime is Utc");
		Check (u.ToLocalTime ().Kind == DateTimeKind.Local, "UtcNow.ToLocalTime is Local");

		double skew = (n.ToUniversalTime () - u).TotalSeconds;
		Check (skew > -3 && skew < 3, "Now.ToUniversalTime agrees with UtcNow: " + skew);

		double round = (u.ToLocalTime ().ToUniversalTime () - u).TotalSeconds;
		Check (round > -3 && round < 3, "local round trip: " + round);

		DateTime t = new DateTime (2000, 1, 1, 12, 0, 0, DateTimeKind.Utc);
		Check (t.ToLocalTime ().ToUniversalTime () == t, "a fixed instant survives the round trip");
		Check (t.AddHours (1) > t, "ordering");

		Console.WriteLine ("ran {0}, failed {1}", ran, failed);
		if (failed == 0)
			Console.WriteLine ("ok");
	}
}
