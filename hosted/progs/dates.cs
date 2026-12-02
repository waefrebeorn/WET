using System;
using System.Globalization;

// DateTime.Parse is the inverse of the patterns: a shape list measured from the CLR's own flexible
// parser, not remembered. A bare year is a FormatException, a year and a month is the first of the
// month, a time by itself is TODAY, and a Z or an offset is adjusted to LOCAL time and leaves
// Kind=Local -- which is why the same instant prints as 08:45.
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
        S("p1", () => DateTime.Parse("2026-12-01").ToString("yyyy-MM-dd HH:mm:ss.fffffff"));
        S("p2", () => DateTime.Parse("12/1/2026").ToString("yyyy-MM-dd HH:mm:ss"));
        S("p3", () => DateTime.Parse("12/1/2026 1:45 PM").ToString("yyyy-MM-dd HH:mm:ss"));
        S("p4", () => DateTime.Parse("1:45 PM").ToString("HH:mm:ss"));
        S("p5", () => DateTime.Parse("December 1, 2026").ToString("yyyy-MM-dd"));
        S("p6", () => DateTime.Parse("2026-12-01T13:45:30").ToString("yyyy-MM-ddTHH:mm:ss"));
        S("p7", () =>
        {
            DateTime x = DateTime.Parse("2026-12-01T13:45:30Z");
            return x.ToString("yyyy-MM-ddTHH:mm:ss") + "|" + x.Kind;
        });
        S("p8", () => DateTime.Parse("2026-12-01T13:45:30.1234567").ToString("fff"));
        S("p9", () =>
        {
            DateTime x = DateTime.Parse("Tue, 01 Dec 2026 13:45:30 GMT");
            return x.ToString("yyyy-MM-dd HH:mm:ss") + "|" + x.Kind;
        });
        S("p10", () => DateTime.Parse("garbage").ToString());
        S("p11", () =>
        {
            DateTime x = DateTime.Parse("2026-12-01T13:45:30-05:00");
            return x.ToString("yyyy-MM-ddTHH:mm:ss") + "|" + x.Kind;
        });

        // Exact: one pattern, matched whole. A pattern that names neither a date nor a time is not
        // a date, and the CLR refuses it.
        S("pe1", () => DateTime.ParseExact("2026-12-01", "yyyy-MM-dd", CultureInfo.InvariantCulture).ToString("yyyy-MM-dd"));
        S("pe2", () => DateTime.ParseExact("12/01/2026", "MM/dd/yyyy", null).ToString("yyyy-MM-dd"));
        S("pe3", () => DateTime.ParseExact("01 Dec 2026", "dd MMM yyyy", CultureInfo.InvariantCulture).ToString("yyyy-MM-dd"));
        S("pe4", () => DateTime.ParseExact("garbage", "yyyy-MM-dd", null).ToString());
        S("pe5", () => DateTime.ParseExact("13:45:30", "HH':'mm':'ss", null).ToString("HH:mm:ss"));

        // TryParse answers false and leaves the DEFAULT DateTime -- 0001-01-01, a real value, not a
        // null reference.
        S("tp1", () =>
        {
            DateTime d1;
            bool ok = DateTime.TryParse("2026-12-01", out d1);
            return ok + "|" + d1.ToString("yyyy-MM-dd");
        });
        S("tp2", () =>
        {
            DateTime d2;
            bool ok = DateTime.TryParse("nope", out d2);
            return ok + "|" + d2.ToString("yyyy-MM-dd");
        });
        S("tp3", () =>
        {
            DateTime d3;
            bool ok = DateTime.TryParseExact("2026-13-01", "yyyy-MM-dd", null, DateTimeStyles.None, out d3);
            return ok + "|" + d3.ToString("yyyy-MM-dd");
        });
        S("tp4", () =>
        {
            DateTime d4;
            bool ok = DateTime.TryParseExact("2026-12-01", "yyyy-MM-dd", null, DateTimeStyles.None, out d4);
            return ok + "|" + d4.ToString("yyyy-MM-dd");
        });

        // The shapes: a bare year is not one, a year and a month is, and the separators the culture
        // uses are the ones it accepts.
        S("p12", () => DateTime.Parse("2026").ToString("yyyy-MM-dd HH:mm"));
        S("p13", () => DateTime.Parse("2026-12").ToString("yyyy-MM-dd"));
        S("p14", () => DateTime.Parse(" 2026-12-01 ").ToString("yyyy-MM-dd"));
        S("p15", () => DateTime.Parse("2026/12/01").ToString("yyyy-MM-dd"));
        S("p16", () => DateTime.Parse("12-1-2026").ToString("yyyy-MM-dd"));
        S("p17", () => DateTime.Parse("2026-12-01 13:45").ToString("HH:mm"));
    }
}
