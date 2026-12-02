using System;
using System.Globalization;

// DateTime's standard formats ARE the culture's patterns, and the culture's patterns are read from
// the host rather than remembered. The five culture-invariant ones ("s", "u", "o", "R") are
// constants by specification, "U" is the full form of a LOCAL value converted to UTC, and "z"/"K"
// come from the machine's own offset for that instant.
class Program
{
    static void S(string tag, Func<string> f)
    {
        string r;
        try { r = f(); } catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=[" + r + "]");
    }

    static void Main()
    {
        DateTime d = new DateTime(2026, 12, 1, 13, 45, 30, 123);
        DateTime u = new DateTime(2026, 12, 1, 13, 45, 30, DateTimeKind.Utc);
        DateTime summer = new DateTime(2026, 7, 1, 12, 0, 0, DateTimeKind.Local);

        // The standard letters, from the culture's own patterns.
        S("d", () => d.ToString("d"));
        S("D", () => d.ToString("D"));
        S("t", () => d.ToString("t"));
        S("T", () => d.ToString("T"));
        S("f", () => d.ToString("f"));
        S("F", () => d.ToString("F"));
        S("g", () => d.ToString("g"));
        S("G", () => d.ToString("G"));
        S("M", () => d.ToString("M"));
        S("Y", () => d.ToString("Y"));
        S("def", () => d.ToString());

        // Culture-invariant by specification: "R" and "u" write the value's own digits (they do
        // NOT convert), "U" converts a local value to UTC, "o"/"O" round-trip with the kind.
        S("R", () => d.ToString("R"));
        S("u", () => d.ToString("u"));
        S("U", () => d.ToString("U"));
        S("s", () => d.ToString("s"));
        S("O", () => d.ToString("O"));
        S("o_utc", () => u.ToString("o"));

        // Custom patterns: components, the culture's separators, and the offset from the machine's
        // own view of the zone -- which changes across a daylight-saving boundary.
        S("c_hh", () => d.ToString("HH:mm:ss.fff"));
        S("c_12", () => d.ToString("h:mm tt"));
        S("c_M", () => d.ToString("MMMM d, yyyy"));
        S("c_ddd", () => d.ToString("ddd"));
        S("c_dddd", () => d.ToString("dddd"));
        S("c_K", () => d.ToString("yyyy-MM-ddTHH:mm:ssK"));
        S("c_zzz", () => d.ToString("zzz"));
        S("c_F", () => d.ToString("FFFF"));
        S("c_frac", () => d.ToString("ss.fffffff"));
        S("c_escape", () => d.ToString("MMM \\'d\\'"));
        S("c_trim", () => d.ToString("MMM d"));
        S("c_short", () => d.ToString("M/d/yy"));
        S("winter_off", () => new DateTime(2026, 1, 15, 9, 0, 0, DateTimeKind.Local).ToString("zzz"));
        S("summer_off", () => summer.ToString("zzz"));
        S("summer_utc", () => summer.ToUniversalTime().ToString("HH:mm"));

        // InvariantCulture is a different set of patterns from the host's, and it is the one
        // culture this runtime can answer exactly.
        S("inv_d", () => d.ToString("d", CultureInfo.InvariantCulture));
        S("inv_G", () => d.ToString("G", CultureInfo.InvariantCulture));
        S("inv_D", () => d.ToString("D", CultureInfo.InvariantCulture));

        Console.WriteLine("kind=" + d.Kind + " tick=" + d.Ticks + " doy=" + d.DayOfYear +
                          " dow=" + d.DayOfWeek);
    }
}
