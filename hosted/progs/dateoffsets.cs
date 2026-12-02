using System;
using System.Globalization;

// A DateTimeOffset is a CLOCK TIME plus an offset. Its default ToString carries the offset and "G"
// does not; "O" writes "+00:00" and never "Z"; comparison is on the instant; arithmetic moves the
// clock and leaves the offset where it was.
class Program
{
    static void S(string tag, Func<string> f)
    {
        string r;
        try { r = f(); }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=[" + r + "]");
    }

    static void Main()
    {
        DateTime dt = new DateTime(2026, 12, 1, 13, 45, 30);
        DateTimeOffset o1 = new DateTimeOffset(dt);
        DateTimeOffset o2 = new DateTimeOffset(2026, 12, 1, 13, 45, 30, TimeSpan.FromHours(-5));
        DateTimeOffset o3 = new DateTimeOffset(dt, TimeSpan.FromHours(2));

        // Construction: an Unspecified DateTime takes the LOCAL offset; the offset prints as a span.
        S("o1", () => o1.ToString("O") + "|" + o1.Offset);
        S("o2", () => o2.ToString("O") + "|" + o2.Offset);
        S("o3", () => o3.ToString("O") + "|" + o3.Offset);

        // The three faces of one value, and the two tick counts that differ by the offset.
        S("utc", () => o2.UtcDateTime.ToString("yyyy-MM-dd HH:mm:ss") + "|" + o2.UtcTicks);
        S("loc", () => o2.LocalDateTime.ToString("yyyy-MM-dd HH:mm:ss"));
        S("dtp", () => o2.DateTime.ToString("yyyy-MM-dd HH:mm:ss") + "|" + o2.DateTime.Kind);
        S("ticks", () => o2.Ticks + "|" + o2.UtcTicks);
        S("parts", () => o2.Year + "|" + o2.Month + "|" + o2.Day + "|" + o2.Hour + "|" +
                          o2.Minute + "|" + o2.Second + "|" + o2.DayOfWeek + "|" + o2.DayOfYear);

        // Comparison is on the INSTANT, not on the fields.
        S("cmp", () => (o2 == o3) + "|" + o2.Equals(o3) + "|" + o2.CompareTo(o3));
        S("cmp2", () => (o2 == o2.ToOffset(TimeSpan.FromHours(3))).ToString());
        S("lt", () => (o2 < o3) + "|" + (o2 > o3));

        // Arithmetic moves the clock; the offset stays where it was.
        S("add", () => o2.AddHours(2).ToString("O"));
        S("addm", () => o2.AddMonths(1).ToString("O"));
        S("addd", () => o2.AddDays(-1).ToString("O"));
        S("sub", () => (o2 - o2.AddHours(1)).TotalHours.ToString());

        // ToOffset is the one operation that moves the clock WITH the offset.
        S("tofs", () => o2.ToOffset(TimeSpan.FromHours(3)).ToString("O"));
        S("touniv", () => o2.ToUniversalTime().ToString("O"));
        S("toloc", () => o2.ToLocalTime().ToString("O"));

        // Formatting: the default carries the offset, "s" and "G" do not, and the culture's own
        // patterns fill in d and T.
        S("fmt_default", () => o2.ToString());
        S("fmt_s", () => o2.ToString("s") + "|" + o2.ToString("G"));
        S("fmt_d", () => o2.ToString("d") + "|" + o2.ToString("T"));
        S("fmt_z", () => o2.ToString("zzz") + "|" + o2.ToString("zz"));
        S("fmt_r", () => o2.ToString("r"));

        // Parsing: no suffix means the LOCAL offset, "Z" is +00:00, and an explicit offset is kept.
        S("parse1", () => DateTimeOffset.Parse("2026-12-01T13:45:30-05:00").ToString("O"));
        S("parse2", () => DateTimeOffset.Parse("2026-12-01T13:45:30Z").ToString("O"));
        S("parse3", () => DateTimeOffset.Parse("2026-12-01 13:45:30").ToString("O"));
        S("parse4", () => DateTimeOffset.Parse("2026-12-01").ToString("O"));
        S("parse5", () => DateTimeOffset.Parse("12/1/2026 1:45 PM").ToString("O"));
        S("tryp", () =>
        {
            DateTimeOffset v;
            bool ok = DateTimeOffset.TryParse("x", out v);
            return ok + "|" + v.ToString("O");
        });

        // The boundaries, and an offset that is not a whole minute in hours.
        S("min", () => DateTimeOffset.MinValue.ToString("O"));
        S("max", () => DateTimeOffset.MaxValue.ToString("O"));
        S("ofs0", () => new DateTimeOffset(2026, 12, 1, 0, 0, 0, TimeSpan.Zero).ToString("O"));
        S("bad_ofs", () => new DateTimeOffset(2026, 12, 1, 0, 0, 0, TimeSpan.FromMinutes(90)).Offset.ToString());
    }
}
