using System;
using System.Globalization;

// TimeSpan's constant formats, IFormattable called directly, and a null argument in a format
// string. Every constant was measured against the CLR: "c" writes the fraction only when it is
// non-zero but always seven digits when it is, "g" leaves the hours unpadded and joins the days
// with a colon, and "G" always writes the fraction.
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
        TimeSpan a = new TimeSpan(1, 2, 3, 4);
        TimeSpan b = new TimeSpan(0, 1, 2, 3);
        TimeSpan c = new TimeSpan(0, 0, 0, 0, 500);
        TimeSpan d = new TimeSpan(-1, -2, -3, -4);
        TimeSpan e = TimeSpan.FromTicks(1234567);

        S("c_a", () => a.ToString());
        S("c_b", () => b.ToString());
        S("c_c", () => c.ToString());
        S("c_d", () => d.ToString());
        S("c_e", () => e.ToString());
        S("f_c", () => a.ToString("c"));
        S("f_g", () => a.ToString("g"));
        S("f_G", () => a.ToString("G"));
        S("f_t", () => a.ToString("t"));
        S("f_T", () => a.ToString("T"));
        S("f_hh", () => a.ToString("hh"));
        S("f_dd", () => a.ToString("dd"));
        S("f_pat", () => a.ToString("mm\\:ss"));

        // The parts, not the whole.
        Console.WriteLine("days=" + a.Days + " hrs=" + a.Hours + " ms=" + a.Milliseconds +
                          " tot=" + (int)a.TotalMinutes);
        Console.WriteLine("cmp=" + (a > b) + " eq=" + (a == new TimeSpan(1, 2, 3, 4)) +
                          " add=" + a.Add(TimeSpan.FromMinutes(30)).ToString());

        // IFormattable called directly is the interface's own method: no per-type intrinsic covers
        // it, so it must dispatch on the value the same way a format field does.
        S("if_d", () => ((IFormattable)1234.5678).ToString("F2", CultureInfo.InvariantCulture));
        S("if_i", () => ((IFormattable)42).ToString("D5", CultureInfo.InvariantCulture));
        S("if_m", () => ((IFormattable)1.005m).ToString("F2", CultureInfo.InvariantCulture));
        S("if_x", () => ((IFormattable)255).ToString("X2", null));
        S("if_dt", () => ((IFormattable)new DateTime(2026, 12, 1, 13, 45, 0)).ToString("HH:mm",
                                                                                    CultureInfo.InvariantCulture));

        // A null argument contributes nothing; it is not a NullReferenceException.
        S("null_arg", () => string.Format("{0}|", (object)null));
        S("null_pad", () => string.Format("{0,5}|", (object)null));
        S("pad_ts", () => string.Format("{0,14}", a));
        S("pad_dt", () => string.Format("{0,12:yyyy-MM-dd}|", new DateTime(2026, 12, 1)));
        S("pad_bool", () => string.Format("{0,-6}|", true));
        Console.WriteLine("dt_std=" + new DateTime(2026, 12, 1, 13, 45, 30).ToString("s") + "|" +
                          new DateTime(2026, 12, 1, 13, 45, 30).ToString("T"));
    }
}
