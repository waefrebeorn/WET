using System;
using System.Globalization;

// Composite formatting: the FIELD decides where the value goes, the WIDTH decides the padding and
// the SPECIFIER decides which formatter runs. All three were measured against the CLR, including
// the ones that used to be refused by name.
class Program
{
    static void S(string tag, string s) { Console.WriteLine(tag + "=[" + s + "]"); }

    static void Main()
    {
        // Alignment pads with spaces AFTER formatting, positive to the right, negative to the
        // left, and the width counts the characters of the result.
        S("al_right", string.Format("{0,10}|", 42));
        S("al_left", string.Format("{0,-10}|", 42));
        S("al_fmt", string.Format("{0,10:F2}|", 3.14159));
        S("al_neg", string.Format("{0,-10:F2}|", -3.14159));
        S("al_str", string.Format("{0,5}|{1,-5}|", "ab", "cd"));
        S("al_zero", string.Format("{0,0}|", 1));
        S("al_narrow", string.Format("{0,2}|", 12345));

        // The specifier belongs to the VALUE: X is a bit pattern, D pads, N groups, P scales.
        S("sp_x", string.Format("{0:X8}", 255));
        S("sp_d", string.Format("{0:D6}", -42));
        S("sp_np", string.Format("{0:N2} and {1:P1}", 1234.5678, 0.125));
        S("sp_e", string.Format("{0:E2}", 1234.5));
        S("sp_g", string.Format("{0:G4}", 1234.5678));
        S("sp_c", string.Format("{0:C2}", 12.5));
        S("sp_date", string.Format("{0:yyyy-MM-dd}", new DateTime(2026, 12, 1)));

        // A custom picture: 0 is a required place, # an optional one, and the picture rounds the
        // same fifteen-digit spelling the standard specifiers do.
        S("cu_f2", string.Format("{0:0.00}", 1.005));
        S("cu_group", string.Format("{0:#,##0.0}", 12345.678));
        S("cu_pad", string.Format("{0:00.0}", 5.5));
        S("cu_zero", string.Format("{0:0}", 0.5));
        S("cu_hash", string.Format("{0:#.##}", 1.5));
        S("cu_lit", string.Format("{0:$#,##0.00}", 1234.5));
        S("cu_pct", string.Format("{0:0.0%}", 0.1234));

        S("lit", string.Format("{{literal}} {0}", 7));

        // A provider picks the culture; InvariantCulture is the one CultureInfo this runtime
        // models, and it is the only one whose separators can be answered exactly.
        S("prov", 1234.5678.ToString("F2", CultureInfo.InvariantCulture));
        S("prov_n", 1234567.891.ToString("N2", CultureInfo.InvariantCulture));
        S("prov_p", 0.125.ToString("P1", CultureInfo.InvariantCulture));

        // StringBuilder.AppendFormat is String.Format followed by Append, not a second formatter.
        System.Text.StringBuilder sb = new System.Text.StringBuilder();
        sb.AppendFormat("{0,6:F1}", 1.25);
        sb.Append('|');
        sb.AppendFormat("{0:X4}", 255);
        Console.WriteLine("sb=" + sb.ToString());
    }
}
