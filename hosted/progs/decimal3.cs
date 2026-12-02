using System;
using System.Globalization;

// Decimal's format surface: G counts SIGNIFICANT digits and switches to scientific, E writes a
// three-digit exponent (G only two), the currency NEGATIVE pattern can parenthesise, and "D"/"X"
// are integral formats a decimal does not have.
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
        decimal a = 1234.5678m, b = 0.000123m, c = -1234.5m, z = 0m;

        // G is significant digits, default is the value's own scale, and G0 means DEFAULT.
        S("g", () => a.ToString("G"));
        S("g5", () => a.ToString("G5"));
        S("g0", () => a.ToString("G0"));
        S("g9", () => a.ToString("G9"));
        S("g2", () => a.ToString("G2"));
        S("g_trail", () => (1.500m).ToString("G") + "|" + (1.500m).ToString() + "|" + (1.500m).ToString("F3"));
        S("g_scale", () => (0.000001m).ToString("G") + "|" + (1e-10m).ToString("G"));

        // E: a THREE-digit exponent, and the letter takes the specifier's case.
        S("e", () => a.ToString("E"));
        S("e2", () => a.ToString("E2"));
        S("e_low", () => a.ToString("e4"));
        S("e_b", () => b.ToString("E3"));

        // Currency: the SYMBOL and the NEGATIVE PATTERN, which on this machine parenthesises.
        S("c", () => a.ToString("C"));
        S("c0", () => a.ToString("C0"));
        S("c2n", () => c.ToString("C2"));
        S("c_neg", () => (-1234.5678m).ToString("C1"));

        S("n", () => a.ToString("N"));
        S("n4", () => a.ToString("N4"));
        S("f", () => a.ToString("F"));
        S("def", () => a.ToString());
        S("defz", () => z.ToString() + "|" + (0.000m).ToString() + "|" + (1.0m).ToString());
        S("p_neg", () => (-0.1234m).ToString("P1"));

        // D and X are INTEGRAL formats: a decimal does not have them.
        S("x", () => a.ToString("X"));
        S("d", () => ((decimal)1234).ToString("D"));

        // Parsing: the currency symbol is a separator to skip, parentheses are negative, and a hex
        // style is an ArgumentException rather than a hex parse.
        S("str_style", () => decimal.Parse("1,234.56").ToString());
        S("str_cur", () => decimal.Parse("$1,234.56", NumberStyles.Currency).ToString());
        S("str_cur2", () => decimal.Parse("(1,234.56)", NumberStyles.Currency).ToString());
        S("str_hex", () => decimal.Parse("FF", NumberStyles.HexNumber).ToString());
        S("str_exp", () => decimal.Parse("1.5e3", NumberStyles.Float).ToString());
        S("tryp", () =>
        {
            decimal v;
            return decimal.TryParse("12.5", out v) + "|" + v.ToString();
        });
        S("tryp_bad", () =>
        {
            decimal v;
            bool ok = decimal.TryParse("x", out v);
            return ok + "|" + v.ToString();
        });
        S("parse_bad", () => decimal.Parse("x").ToString());
    }
}
