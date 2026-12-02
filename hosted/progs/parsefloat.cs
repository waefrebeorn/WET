using System;
using System.Globalization;

// Double.Parse's grammar is .NET's, not strtod's: no word "Infinity", a case-sensitive "NaN", hex
// refused, overflow by exception, and every style flag gating one token. The special values are
// CULTURE data -- en-US writes infinity as one character, InvariantCulture as a word.
class Program
{
    static void S(string tag, Func<string> f)
    {
        string r;
        try { r = f(); }
        catch (Exception e) { r = "!" + e.GetType().Name; }
        Console.WriteLine(tag + "=[" + r + "]");
    }

    static void P(string t)
    {
        S(t, () => double.Parse(t).ToString("R"));
    }

    static void Main()
    {
        // The symbolic tokens: exactly "NaN", case-sensitive; the word "Infinity" is NOT one.
        P("NaN");
        P("nan");
        P("NAN");
        P("Infinity");
        P("-Infinity");
        P("inf");

        // Plus and minus, the separators, and the literals that are close but wrong.
        P("+1");
        P("-1");
        P("--1");
        P("1,234.56");
        P("1,234");
        P("1.");
        P(".5");
        P(".");
        P("1e");
        P("e5");
        P("");
        P(" ");
        P("");
        P("1e5");
        P("1E+5");
        P("1.5e-3");
        P("0x10");
        P("00012");
        P("1 2");

        // Overflow is an exception, underflow is a zero.
        S("big", () => double.Parse("1.7976931348623159E+308").ToString("R"));
        S("edge", () => double.Parse("1.7976931348623157E+308").ToString("R"));
        S("tiny", () => double.Parse("4.9e-324").ToString("R") + "|" + double.Parse("1e-330").ToString("R"));

        // Styles gate each token: whitespace, exponent, thousands, currency, hex.
        S("st_none_ws", () => double.Parse(" 5 ", NumberStyles.None).ToString("R"));
        S("st_none", () => double.Parse("5", NumberStyles.None).ToString("R"));
        S("st_none_exp", () => double.Parse("5e2", NumberStyles.None).ToString("R"));
        S("st_url", () => double.Parse("1,234", NumberStyles.Integer).ToString("R"));
        S("st_cur", () => double.Parse("$1,234.56", NumberStyles.Currency).ToString("R"));
        S("st_cur_neg", () => double.Parse("(1,234.56)", NumberStyles.Currency).ToString("R"));
        S("st_cur_suf", () => double.Parse("5$", NumberStyles.Currency).ToString("R"));
        S("st_cur_sign", () => double.Parse("-$5", NumberStyles.Currency).ToString("R"));
        S("st_cur_plain", () => double.Parse("$5", NumberStyles.Number).ToString("R"));
        S("st_hex", () => double.Parse("FF", NumberStyles.HexNumber).ToString("R"));

        // TryParse: false leaves a zero, and the styles overload is the same parser.
        S("tp_bad", () =>
        {
            double v;
            bool ok = double.TryParse("x", out v);
            return ok + "|" + v.ToString("R");
        });
        S("tp_cur", () =>
        {
            double v;
            bool ok = double.TryParse("$12.50", NumberStyles.Currency, CultureInfo.InvariantCulture, out v);
            return ok + "|" + v.ToString("R");
        });

        // Single is the same grammar at the narrower width, and its own overflow.
        S("f1", () => float.Parse("1.5e3", NumberStyles.Float).ToString("R"));
        S("f2", () => float.Parse("0.1").ToString("R"));
        S("f3", () => (0.1f + 0.2f).ToString("R"));
        S("f4", () => float.Parse("1e40", NumberStyles.Float).ToString("R"));
        S("f5", () =>
        {
            float fv;
            bool ok = float.TryParse("1e40", NumberStyles.Float, null, out fv);
            return ok + "|" + fv.ToString("R");
        });

        // The special values are the culture's: a symbol in en-US, a WORD in InvariantCulture.
        S("inf_host", () => double.PositiveInfinity.ToString() + "|" + double.PositiveInfinity.ToString("F2"));
        S("inf_inv", () => double.PositiveInfinity.ToString("F2", CultureInfo.InvariantCulture));
        S("nan_inv", () => double.NaN.ToString("F2", CultureInfo.InvariantCulture));

        // NumberFormat is a table of properties, not a formatting call.
        S("nf_host", () => CultureInfo.CurrentCulture.NumberFormat.PositiveInfinitySymbol + "|" +
                            CultureInfo.CurrentCulture.NumberFormat.NaNSymbol + "|" +
                            CultureInfo.CurrentCulture.NumberFormat.NumberDecimalSeparator);
        S("nf_inv", () => CultureInfo.InvariantCulture.NumberFormat.PositiveInfinitySymbol + "|" +
                           CultureInfo.InvariantCulture.NumberFormat.CurrencyNegativePattern + "|" +
                           CultureInfo.InvariantCulture.NumberFormat.CurrencyDecimalDigits);
        S("nf_name", () => CultureInfo.CurrentCulture.Name + "|" + CultureInfo.InvariantCulture.Name.Length);

        // A newline INSIDE a string is written as it is: only the line ending is CR LF.
        Console.WriteLine("a\nb");
        Console.Write("c");
        Console.WriteLine();
        Console.Write("\td\n");
    }
}
